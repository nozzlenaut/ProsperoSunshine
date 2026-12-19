// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.session

import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.lifecycle.LiveData
import androidx.lifecycle.MutableLiveData
import com.gameblabla.chiaki.common.LogManager
import com.gameblabla.chiaki.lib.*
import java.util.concurrent.Executors

sealed class StreamState
object StreamStateIdle: StreamState()
object StreamStateConnecting: StreamState()
object StreamStateConnected: StreamState()
data class StreamStateCreateError(val error: CreateError): StreamState()
data class StreamStateQuit(val reason: QuitReason, val reasonString: String?): StreamState()
data class StreamStateLoginPinRequest(val pinIncorrect: Boolean): StreamState()

class StreamSession(val connectInfo: ConnectInfo, val logManager: LogManager, val logVerbose: Boolean, val input: StreamInput)
{
	// All native Session calls, including stop/join/free, run on this single worker.
	// The Android lifecycle and LiveData remain on the main thread.
	private val worker = Executors.newSingleThreadExecutor()
	private val main = Handler(Looper.getMainLooper())
	private var nativeSession: Session? = null // worker only
	private var nativeGeneration = -1L // worker only
	@Volatile private var generation = 0L
	private var desiredRunning = false
	private var closed = false
	private var startQueued = false
	private var connectedOnce = false
	private var automaticRetries = 0
	private var statsInFlight = false

	private val _state = MutableLiveData<StreamState>(StreamStateIdle)
	val state: LiveData<StreamState> get() = _state
	private val _rumbleState = MutableLiveData<RumbleEvent>(RumbleEvent(0U, 0U))
	val rumbleState: LiveData<RumbleEvent> get() = _rumbleState

	private var surface: Surface? = null
	private var attachedHolder: SurfaceHolder? = null

	init
	{
		input.controllerStateChangedCallback = { controllerState ->
			// Preserve press/release order and copy mutable touch objects before handing
			// data off to the worker. Do not queue input while starting or stopping.
			if(!closed && desiredRunning && _state.value == StreamStateConnected)
			{
				val token = generation
				val snapshot = controllerState.copy(touches = controllerState.touches.map { it.copy() }.toTypedArray())
				worker.execute {
					if(generation == token && nativeGeneration == token)
						nativeSession?.setControllerState(snapshot)
				}
			}
		}
	}

	private fun stopNativeSession()
	{
		val session = nativeSession
		nativeSession = null
		nativeGeneration = -1L
		session?.dispose()
	}

	private fun invalidateSession()
	{
		// Immediately invalidate pending input, surface work and callbacks before
		// asynchronous destruction. The next start will be ordered after shutdown.
		generation++
		startQueued = false
		worker.execute { stopNativeSession() }
		_rumbleState.value = RumbleEvent(0U, 0U)
	}

	fun shutdown()
	{
		if(closed)
			return
		desiredRunning = false
		invalidateSession()
		_state.value = StreamStateIdle
	}

	fun close()
	{
		if(closed)
			return
		shutdown()
		closed = true
		input.controllerStateChangedCallback = null
		attachedHolder?.removeCallback(surfaceCallback)
		attachedHolder = null
		surface = null
		worker.shutdown()
	}

	fun pause() = shutdown()

	fun resume()
	{
		if(closed || desiredRunning)
			return
		desiredRunning = true
		connectedOnce = false
		automaticRetries = 0
		_state.value = StreamStateConnecting
		startWhenSurfaceReady()
	}

	private fun startWhenSurfaceReady()
	{
		val target = surface ?: return
		if(closed || !desiredRunning || startQueued || !target.isValid)
			return
		startQueued = true
		val token = ++generation
		val controllerState = input.controllerState
		val initialInput = controllerState.copy(touches = controllerState.touches.map { it.copy() }.toTypedArray())
		worker.execute {
			if(generation != token)
				return@execute
			try
			{
				val session = Session(connectInfo, logManager.createNewFile().file.absolutePath, logVerbose)
				nativeSession = session
				nativeGeneration = token
				session.eventCallback = { event -> eventCallback(token, event) }
				if(generation != token || !target.isValid)
				{
					stopNativeSession()
					main.post {
						if(generation == token && !closed)
							startQueued = false
					}
					return@execute
				}
				// The decoder must have its surface before the first profile/header arrives.
				if(!session.setSurface(target))
					throw CreateError(ErrorCode(1)) // CHIAKI_ERR_UNKNOWN
				if(generation != token)
				{
					stopNativeSession()
					return@execute
				}
				val result = session.start()
				if(!result.isSuccess)
					throw CreateError(result)
				session.setControllerState(initialInput)
			}
			catch(e: CreateError)
			{
				stopNativeSession()
				main.post {
					if(generation == token && !closed)
						_state.value = StreamStateCreateError(e)
				}
			}
			catch(e: Exception)
			{
				Log.e("StreamSession", "Failed to start stream session", e)
				stopNativeSession()
				main.post {
					if(generation == token && !closed)
						_state.value = StreamStateCreateError(CreateError(ErrorCode(1)))
				}
			}
		}
	}

	private fun eventCallback(token: Long, event: Event)
	{
		main.post {
			if(closed || !desiredRunning || generation != token)
				return@post
			when(event)
			{
				is ConnectedEvent -> {
					connectedOnce = true
					_state.value = StreamStateConnected
					// Refresh state after connection establishment, including buttons
					// pressed while the connection was being negotiated.
					val current = input.controllerState
					val snapshot = current.copy(touches = current.touches.map { it.copy() }.toTypedArray())
					worker.execute {
						if(generation == token && nativeGeneration == token)
							nativeSession?.setControllerState(snapshot)
					}
				}
				is QuitEvent -> {
					_rumbleState.value = RumbleEvent(0U, 0U)
					// Only reconnect after a known established stream disconnect, or a
					// connection failure during that recovery. Never retry PIN/account/
					// version rejection, console shutdown, or a generic unknown error.
					val retryable = event.reason.value == 11 ||
						(automaticRetries > 0 && event.reason.value in listOf(3, 8, 9))
					if(connectedOnce && retryable && automaticRetries < 2 && surface?.isValid == true)
					{
						automaticRetries++
						invalidateSession()
						val retryGeneration = generation
						_state.value = StreamStateConnecting
						main.postDelayed({
							if(!closed && desiredRunning && generation == retryGeneration)
								startWhenSurfaceReady()
						}, automaticRetries * 1000L)
					}
					else
					{
						_state.value = StreamStateQuit(event.reason, event.reasonString)
						worker.execute {
							if(nativeGeneration == token)
								stopNativeSession()
						}
					}
				}
				is LoginPinRequestEvent -> _state.value = StreamStateLoginPinRequest(event.pinIncorrect)
				is RumbleEvent -> _rumbleState.value = event
			}
		}
	}

	private fun changeSurface(newSurface: Surface?)
	{
		if(closed || surface === newSurface)
			return
		val hadSession = startQueued
		surface = newSurface
		if(hadSession)
			invalidateSession()
		if(desiredRunning)
		{
			_state.value = StreamStateConnecting
			startWhenSurfaceReady()
		}
	}

	private val surfaceCallback = object: SurfaceHolder.Callback
	{
		override fun surfaceCreated(holder: SurfaceHolder)
		{
			if(holder === attachedHolder)
				changeSurface(holder.surface)
		}

		override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int)
		{
			if(holder === attachedHolder)
			{
				changeSurface(holder.surface)
				startWhenSurfaceReady()
			}
		}

		override fun surfaceDestroyed(holder: SurfaceHolder)
		{
			if(holder === attachedHolder)
				changeSurface(null)
		}
	}

	fun attachToSurfaceView(surfaceView: SurfaceView)
	{
		if(closed)
			return
		attachedHolder?.removeCallback(surfaceCallback)
		changeSurface(null)
		attachedHolder = surfaceView.holder
		surfaceView.holder.addCallback(surfaceCallback)
		if(surfaceView.holder.surface.isValid)
			changeSurface(surfaceView.holder.surface)
	}

	fun detachFromSurfaceView(surfaceView: SurfaceView)
	{
		if(attachedHolder !== surfaceView.holder)
			return
		surfaceView.holder.removeCallback(surfaceCallback)
		attachedHolder = null
		changeSurface(null)
	}

	// The UI may request a snapshot once per second. Keep at most one pending
	// request so stats can never create a queue of stale input/teardown work.
	fun requestStats(callback: (LongArray?) -> Unit)
	{
		if(closed || !desiredRunning || _state.value != StreamStateConnected || statsInFlight)
			return
		statsInFlight = true
		val token = generation
		worker.execute {
			val snapshot = if(generation == token && nativeGeneration == token)
				nativeSession?.stats() else null
			main.post {
				statsInFlight = false
				if(!closed && generation == token)
					callback(snapshot)
			}
		}
	}

	fun setLoginPin(pin: String)
	{
		if(closed || !desiredRunning)
			return
		val token = generation
		worker.execute {
			if(generation == token && nativeGeneration == token)
				nativeSession?.setLoginPin(pin)
		}
	}
}
