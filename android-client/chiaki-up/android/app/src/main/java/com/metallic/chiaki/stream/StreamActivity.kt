// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.stream

import android.animation.Animator
import android.animation.AnimatorListenerAdapter
import androidx.appcompat.app.AlertDialog
import android.graphics.Matrix
import android.os.*
import android.view.*
import android.widget.EditText
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.isGone
import androidx.core.view.isVisible
import androidx.fragment.app.Fragment
import androidx.lifecycle.*
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.gameblabla.chiaki.R
import com.gameblabla.chiaki.common.Preferences
import com.gameblabla.chiaki.common.ext.viewModelFactory
import com.gameblabla.chiaki.databinding.ActivityStreamBinding
import com.gameblabla.chiaki.lib.ConnectInfo
import com.gameblabla.chiaki.lib.ConnectVideoProfile
import com.gameblabla.chiaki.session.*
import com.gameblabla.chiaki.touchcontrols.DefaultTouchControlsFragment
import com.gameblabla.chiaki.touchcontrols.TouchControlsFragment
import com.gameblabla.chiaki.touchcontrols.TouchpadOnlyFragment
import io.reactivex.disposables.CompositeDisposable
import io.reactivex.rxkotlin.addTo
import java.util.Locale
import com.gameblabla.chiaki.lib.RumbleEvent

private sealed class DialogContents
private object StreamQuitDialog: DialogContents()
private object CreateErrorDialog: DialogContents()
private object PinRequestDialog: DialogContents()

class StreamActivity : AppCompatActivity(), View.OnSystemUiVisibilityChangeListener
{
	companion object
	{
		const val EXTRA_CONNECT_INFO = "connect_info"
		private const val HIDE_UI_TIMEOUT_MS = 2000L
	}

	private lateinit var viewModel: StreamViewModel
	private lateinit var binding: ActivityStreamBinding

	private val uiVisibilityHandler = Handler()

	override fun onCreate(savedInstanceState: Bundle?)
	{
		super.onCreate(savedInstanceState)

		val connectInfo = intent.getParcelableExtra<ConnectInfo>(EXTRA_CONNECT_INFO)
		if(connectInfo == null)
		{
			finish()
			return
		}

		viewModel = ViewModelProvider(this, viewModelFactory {
			StreamViewModel(application, connectInfo)
		})[StreamViewModel::class.java]

		viewModel.input.observe(this)

		binding = ActivityStreamBinding.inflate(layoutInflater)
		setContentView(binding.root)
		supportFragmentManager.fragments.forEach { bindTouchControls(it) }
		window.decorView.setOnSystemUiVisibilityChangeListener(this)

		viewModel.input.controllerPresenceChanged = viewModel::updateControllerPresence
		viewModel.input.refreshControllerPresence()
		binding.sessionMenuButton.setOnClickListener { showSessionMenu() }
		binding.resumePausedButton.setOnClickListener {
			viewModel.userPaused = false
			viewModel.session.resume()
		}
		var syncingControls = false
		viewModel.onScreenControlsEnabled.observe(this, Observer {
			syncingControls = true
			binding.onScreenControlsSwitch.isChecked = it
			syncingControls = false
		})
		binding.onScreenControlsSwitch.setOnCheckedChangeListener { _, isChecked ->
			if(syncingControls) return@setOnCheckedChangeListener
			viewModel.setOnScreenControlsEnabled(isChecked)
			showOverlay()
		}

		viewModel.touchpadOnlyEnabled.observe(this, Observer {
			syncingControls = true
			binding.touchpadOnlySwitch.isChecked = it
			syncingControls = false
		})
		binding.touchpadOnlySwitch.setOnCheckedChangeListener { _, isChecked ->
			if(syncingControls) return@setOnCheckedChangeListener
			viewModel.setTouchpadOnlyEnabled(isChecked)
			showOverlay()
		}

		binding.displayModeToggle.addOnButtonCheckedListener { _, _, _ ->
			adjustStreamViewAspect()
			showOverlay()
		}

		viewModel.session.attachToSurfaceView(binding.surfaceView)
		viewModel.session.state.observe(this, Observer { this.stateChanged(it) })
		adjustStreamViewAspect()

		val preferences = viewModel.preferences
		binding.recenterMotionButton.isVisible = preferences.motionEnabled
		binding.recenterMotionButton.setOnClickListener {
			val message = if(viewModel.input.recenterMotion()) R.string.stream_motion_ready else R.string.stream_motion_unavailable
			android.widget.Toast.makeText(this, message, android.widget.Toast.LENGTH_SHORT).show()
			showOverlay()
		}
		binding.streamStatsSwitch.isChecked = preferences.statsOverlayEnabled
		binding.streamStatsText.isVisible = preferences.statsOverlayEnabled
		binding.streamStatsText.setText(R.string.stream_stats_waiting)
		binding.streamStatsSwitch.setOnCheckedChangeListener { _, checked ->
			preferences.statsOverlayEnabled = checked
			binding.streamStatsText.isVisible = checked
			resetStats()
			if(checked && resumed) {
				statsHandler.removeCallbacks(statsTick)
				statsHandler.post(statsTick)
			} else statsHandler.removeCallbacks(statsTick)
			showOverlay()
		}

		viewModel.input.activeControllerChangedCallback = { stopRumble() }
		if(preferences.rumbleEnabled)
			viewModel.session.rumbleState.observe(this, Observer { event ->
				if(resumed && viewModel.session.state.value == StreamStateConnected)
				{
					try { playRumble(event) } catch(e: RuntimeException) { stopRumble() }
				}
				else stopRumble()
			})
	}

	private var resumed = false
	private val statsHandler = Handler(Looper.getMainLooper())
	private var previousStats: LongArray? = null
	private var previousStatsMs = 0L
	private val statsTick = object: Runnable {
		override fun run()
		{
			if(!resumed || !viewModel.preferences.statsOverlayEnabled) return
			viewModel.session.requestStats { values ->
				if(resumed && viewModel.preferences.statsOverlayEnabled && values != null)
					updateStats(values)
			}
			statsHandler.postDelayed(this, 1000L)
		}
	}
	private fun resetStats()
	{
		previousStats = null
		previousStatsMs = 0L
		binding.streamStatsText.setText(R.string.stream_stats_waiting)
	}

	private fun updateStats(values: LongArray)
	{
		// JNI returns cumulative counters in a fixed order. Output FPS denotes
		// buffers released for rendering, not a measured physical display refresh.
		if(values.size < 32) return
		val now = SystemClock.elapsedRealtime()
		val old = previousStats
		val elapsed = ((now - previousStatsMs) / 1000.0).coerceAtLeast(0.001)
		previousStats = values
		previousStatsMs = now
		if(old == null || old.size != values.size || values[0] < old[0]) return
		fun diff(i: Int) = (values[i] - old[i]).coerceAtLeast(0L)
		fun n(value: Double) = String.format(Locale.US, "%.1f", value)
		val incoming = n(diff(0) / elapsed)
		val output = n(diff(8) / elapsed)
		val units = diff(3) + diff(4)
		val loss = if(units > 0) "${n(diff(4)*100.0/units)}%" else "—"
		val decoder = if(diff(8) > 0) "${n(diff(9)/diff(8)/1000.0)} ms" else "—"
		val wait = if(diff(12) > 0) "${n(diff(11)/diff(12)/1000.0)} ms" else "—"
		val rtt = if(values[7] > 0) "${n(values[7]/1000.0)} ms" else "not measured"
		val profile = viewModel.connectInfo.videoProfile
		val requestedCodec = if(!viewModel.connectInfo.ps5 || profile.codec == com.gameblabla.chiaki.lib.Codec.CODEC_H264) "H.264" else "H.265"
		val mode = if(values[13] != 0L) "low latency" else "standard"
		val resolution = if(values[5] > 0 && values[6] > 0) "${values[5]}×${values[6]}" else "not negotiated"
		binding.streamStatsText.text = buildString {
			appendLine("$resolution  $requestedCodec ($mode)")
			appendLine("Requested ${profile.maxFPS} FPS / ${n(profile.bitrate/1000.0)} Mbps")
			appendLine("Video payload: ${n(diff(19)*8.0/elapsed/1000000.0)} Mbps")
			appendLine("Incoming / output: $incoming / $output FPS")
			appendLine("Missing units (seen frames): $loss")
			appendLine("Dropped / FEC recovered: ${diff(1)} / ${diff(2)}")
			appendLine("Drop: absent ${diff(20)} | incomplete ${diff(21)}")
			appendLine("Drop: recovery ${diff(22)} | decoder ${diff(23)}")
			appendLine("Units: reordered ${diff(24)} | late ${diff(25)} | rejected ${diff(26)}")
			appendLine("Decoder delay: $decoder | input wait: $wait")
			appendLine("Decoder input drops: ${diff(10)}")
            val paced = if(diff(8) > 0) n(diff(27)/diff(8)/1000.0) else "—"
            val jitter = if(diff(8) > 0) n(diff(28)/diff(8)/1000.0) else "—"
            appendLine("Pacing hold: $paced ms | ready jitter: $jitter ms")
            appendLine("Ready gaps: ${diff(29)} | pacing resyncs: ${diff(30)}")
			appendLine("Startup RTT: $rtt")
			appendLine("Audio queued: ${n(values[17]/1000.0)} ms | underruns / overruns: ${diff(14)} / ${diff(15)}")
            append("Audio recovery target: ${n(values[31]/1000.0)} ms")
			if(diff(16) > 0 || diff(18) > 0)
				append("\nAudio trimmed: ${diff(16)} B | route errors: ${diff(18)}")
		}
	}

	private var controllerVibrator: Vibrator? = null
	private var deviceVibrator: Vibrator? = null
	private var controllerManager: VibratorManager? = null

	private fun stopRumble()
	{
		try { if(Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) controllerManager?.cancel() } catch(_: RuntimeException) {}
		controllerManager = null
		try { controllerVibrator?.cancel() } catch(_: RuntimeException) {}
		controllerVibrator = null
		try { deviceVibrator?.cancel() } catch(_: RuntimeException) {}
		deviceVibrator = null
	}

	@Suppress("DEPRECATION")
	private fun playRumble(event: RumbleEvent)
	{
		stopRumble()
		val left = event.left.toInt()
		val right = event.right.toInt()
		val amplitude = maxOf(left, right)
		if(amplitude == 0) return
		// A bounded pulse avoids stuck vibration if the release packet is lost.
		val duration = 300L
		val input = viewModel.input.activeControllerId?.let { InputDevice.getDevice(it) }
		if(input != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S)
		{
			val manager = input.vibratorManager
			val ids = manager.vibratorIds.sorted()
			if(ids.size >= 2)
			{
				val parallel = CombinedVibration.startParallel()
				// Android exposes vibrator IDs, not physical low/high motor labels.
				// Map the first two independently; verify orientation on hardware.
				if(left > 0) parallel.addVibrator(ids[0], VibrationEffect.createOneShot(duration, left))
				if(right > 0) parallel.addVibrator(ids[1], VibrationEffect.createOneShot(duration, right))
				manager.vibrate(parallel.combine())
				controllerManager = manager
				return
			}
		}
		val vibrator = input?.vibrator?.takeIf { it.hasVibrator() }
		if(vibrator != null)
		{
			controllerVibrator = vibrator
			vibrator.vibrate(VibrationEffect.createOneShot(duration, if(vibrator.hasAmplitudeControl()) amplitude else VibrationEffect.DEFAULT_AMPLITUDE))
		}
		else
		{
			val fallback = getSystemService(VIBRATOR_SERVICE) as Vibrator
			if(fallback.hasVibrator())
			{
				deviceVibrator = fallback
				fallback.vibrate(VibrationEffect.createOneShot(duration, if(fallback.hasAmplitudeControl()) amplitude else VibrationEffect.DEFAULT_AMPLITUDE))
			}
		}
	}

	private val controlsDisposable = CompositeDisposable()
	private val boundControlFragments = mutableSetOf<Fragment>()

	override fun onAttachFragment(fragment: Fragment)
	{
		super.onAttachFragment(fragment)
		bindTouchControls(fragment)
	}

	private fun bindTouchControls(fragment: Fragment)
	{
		// Restored fragments may attach inside super.onCreate, before the
		// ViewModel exists. Bind them once when the Activity is ready.
		if(::viewModel.isInitialized && fragment is TouchControlsFragment && boundControlFragments.add(fragment))
		{
			fragment.controllerState
				.subscribe { viewModel.input.touchControllerState = it }
				.addTo(controlsDisposable)
			fragment.onScreenControlsEnabled = viewModel.onScreenControlsEnabled
			if(fragment is TouchpadOnlyFragment)
				fragment.touchpadOnlyEnabled = viewModel.touchpadOnlyEnabled
		}
	}

	override fun onResume()
	{
		super.onResume()
		if(!::viewModel.isInitialized) return
		resumed = true
		if(viewModel.preferences.statsOverlayEnabled) statsHandler.post(statsTick)
		hideSystemUI()
		if(!viewModel.userPaused) viewModel.session.resume()
	}

	override fun onPause()
	{
		resumed = false
		statsHandler.removeCallbacks(statsTick)
		stopRumble()
		if(::binding.isInitialized) resetStats()
		if(::viewModel.isInitialized) viewModel.session.pause()
		super.onPause()
	}

	override fun onDestroy()
	{
		statsHandler.removeCallbacksAndMessages(null)
		uiVisibilityHandler.removeCallbacksAndMessages(null)
		stopRumble()
		if(::viewModel.isInitialized)
		{
			viewModel.input.controllerPresenceChanged = null
			viewModel.input.activeControllerChangedCallback = null
			viewModel.session.detachFromSurfaceView(binding.surfaceView)
		}
		controlsDisposable.dispose()
		super.onDestroy()
	}

	// Android Back / Menu opens a controller-navigable dialog without stealing PS buttons.
	override fun onBackPressed()
	{
		if(::viewModel.isInitialized && dialog == null) showSessionMenu()
		else super.onBackPressed()
	}

	private fun showSessionMenu()
	{
		if(dialog != null) return
		viewModel.input.clearPhysicalState()
		val paused = viewModel.userPaused
		val controls = viewModel.onScreenControlsEnabled.value == true
		val touchpad = viewModel.touchpadOnlyEnabled.value == true
		val items = arrayOf(
			getString(if(paused) R.string.stream_resume else R.string.stream_pause),
			getString(R.string.action_reconnect),
			getString(if(controls) R.string.stream_hide_touch else R.string.stream_show_touch),
			getString(if(touchpad) R.string.stream_hide_touchpad else R.string.stream_show_touchpad),
			getString(R.string.action_quit_session))
		val menu = MaterialAlertDialogBuilder(this)
			.setTitle(if(paused) R.string.stream_paused else R.string.stream_session_menu)
			.setItems(items) { _, which ->
				when(which)
				{
					0 -> {
						viewModel.userPaused = !paused
						if(paused) viewModel.session.resume() else viewModel.session.pause()
					}
					1 -> reconnect()
					2 -> viewModel.setOnScreenControlsEnabled(!controls)
					3 -> viewModel.setTouchpadOnlyEnabled(!touchpad)
					4 -> finish()
				}
			}.setNegativeButton(android.R.string.cancel, null)
			.create()
		dialog = menu
		menu.setOnDismissListener {
			if(dialog === menu) dialog = null
			if(!isFinishing) hideSystemUI()
		}
		// Some Android gamepads emit BUTTON_A/B rather than DPAD_CENTER/BACK.
		menu.setOnKeyListener { _, keyCode, event ->
			when(keyCode)
			{
				KeyEvent.KEYCODE_BUTTON_A -> {
					if(event.action == KeyEvent.ACTION_UP)
					{
						val list = menu.listView
						val pos = list?.selectedItemPosition?.takeIf { it >= 0 } ?: 0
						if(list != null) list.performItemClick(list.selectedView, pos, list.adapter.getItemId(pos))
					}
					true
				}
				KeyEvent.KEYCODE_BUTTON_B -> {
					if(event.action == KeyEvent.ACTION_UP) menu.dismiss()
					true
				}
				else -> false
			}
		}
		menu.show()
	}

	private fun reconnect()
	{
		viewModel.userPaused = false
		viewModel.session.shutdown()
		viewModel.session.resume()
	}

	private val hideSystemUIRunnable = Runnable { hideSystemUI(); hideOverlay() }

	override fun onSystemUiVisibilityChange(visibility: Int)
	{
		if(visibility and View.SYSTEM_UI_FLAG_FULLSCREEN == 0)
			showOverlay()
		else
			hideOverlay()
	}

	private fun showOverlay()
	{
		binding.overlay.animate().cancel()
		binding.overlay.isVisible = true
		binding.overlay.animate()
			.alpha(1.0f)
			.setListener(object: AnimatorListenerAdapter()
			{
				override fun onAnimationEnd(animation: Animator)
				{
					binding.overlay.alpha = 1.0f
				}
			})
		uiVisibilityHandler.removeCallbacks(hideSystemUIRunnable)
		uiVisibilityHandler.postDelayed(hideSystemUIRunnable, HIDE_UI_TIMEOUT_MS)
	}

	private fun hideOverlay()
	{
		binding.overlay.animate()
			.alpha(0.0f)
			.setListener(object: AnimatorListenerAdapter()
			{
				override fun onAnimationEnd(animation: Animator)
				{
					binding.overlay.isGone = true
				}
			})
	}

	override fun onWindowFocusChanged(hasFocus: Boolean)
	{
		super.onWindowFocusChanged(hasFocus)
		if(hasFocus && ::binding.isInitialized)
			hideSystemUI()
		else if(::viewModel.isInitialized)
			viewModel.input.clearPhysicalState()
	}

	private fun hideSystemUI()
	{
		window.decorView.systemUiVisibility = (View.SYSTEM_UI_FLAG_IMMERSIVE
				or View.SYSTEM_UI_FLAG_LAYOUT_STABLE
				or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
				or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
				or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
				or View.SYSTEM_UI_FLAG_FULLSCREEN)
	}

	private var dialogContents: DialogContents? = null
	private var dialog: AlertDialog? = null
		set(value)
		{
			field = value
			if(value == null)
				dialogContents = null
		}

	private fun stateChanged(state: StreamState)
	{
		if(state != StreamStateConnected)
		{
			stopRumble()
			resetStats()
		}
		binding.progressBar.visibility = if(state == StreamStateConnecting) View.VISIBLE else View.GONE
		binding.resumePausedButton.isVisible = viewModel.userPaused && state == StreamStateIdle

		when(state)
		{
			is StreamStateQuit ->
			{
				if(dialogContents != StreamQuitDialog)
				{
					if(state.reason.isError)
					{
						dialog?.dismiss()
						val reasonStr = state.reasonString
						val dialog = MaterialAlertDialogBuilder(this)
							.setMessage(getString(R.string.alert_message_session_quit, state.reason.toString())
									+ (if(reasonStr != null) "\n$reasonStr" else ""))
							.setPositiveButton(R.string.action_reconnect) { _, _ ->
								dialog = null
								reconnect()
							}
							.setOnCancelListener {
								dialog = null
								finish()
							}
							.setNegativeButton(R.string.action_quit_session) { _, _ ->
								dialog = null
								finish()
							}
							.create()
						dialogContents = StreamQuitDialog
						this.dialog = dialog
						dialog.show()
					}
					else
						finish()
				}
			}

			is StreamStateCreateError ->
			{
				if(dialogContents != CreateErrorDialog)
				{
					dialog?.dismiss()
					val dialog = MaterialAlertDialogBuilder(this)
						.setMessage(getString(R.string.alert_message_session_create_error, state.error.errorCode.toString()))
						.setOnDismissListener {
							dialog = null
							finish()
						}
						.setNegativeButton(R.string.action_quit_session) { _, _ -> }
						.create()
					dialogContents = CreateErrorDialog
					this.dialog = dialog
					dialog.show()
				}
			}

			is StreamStateLoginPinRequest ->
			{
				if(dialogContents != PinRequestDialog)
				{
					dialog?.dismiss()

					val view = layoutInflater.inflate(R.layout.dialog_login_pin, null)
					val pinEditText = view.findViewById<EditText>(R.id.pinEditText)

					val dialog = MaterialAlertDialogBuilder(this)
						.setMessage(
							if(state.pinIncorrect)
								R.string.alert_message_login_pin_request_incorrect
							else
								R.string.alert_message_login_pin_request)
						.setView(view)
						.setPositiveButton(R.string.action_login_pin_connect) { _, _ ->
							dialog = null
							viewModel.session.setLoginPin(pinEditText.text.toString())
						}
						.setOnCancelListener {
							dialog = null
							finish()
						}
						.setNegativeButton(R.string.action_quit_session) { _, _ ->
							dialog = null
							finish()
						}
						.create()
					dialogContents = PinRequestDialog
					this.dialog = dialog
					dialog.show()
				}
			}

			else -> {}
		}
	}

	private fun adjustTextureViewAspect(textureView: TextureView)
	{
		val trans = TextureViewTransform(viewModel.session.connectInfo.videoProfile, textureView)
		val resolution = trans.resolutionFor(TransformMode.fromButton(binding.displayModeToggle.checkedButtonId))
		Matrix().also {
			textureView.getTransform(it)
			it.setScale(resolution.width / trans.viewWidth, resolution.height / trans.viewHeight)
			it.postTranslate((trans.viewWidth - resolution.width) * 0.5f, (trans.viewHeight - resolution.height) * 0.5f)
			textureView.setTransform(it)
		}
	}

	private fun adjustSurfaceViewAspect()
	{
		val videoProfile = viewModel.session.connectInfo.videoProfile
		binding.aspectRatioLayout.aspectRatio = videoProfile.width.toFloat() / videoProfile.height.toFloat()
		binding.aspectRatioLayout.mode = TransformMode.fromButton(binding.displayModeToggle.checkedButtonId)
	}

	private fun adjustStreamViewAspect() = adjustSurfaceViewAspect()

	override fun dispatchKeyEvent(event: KeyEvent): Boolean
	{
		if(::viewModel.isInitialized && dialog == null && event.keyCode == KeyEvent.KEYCODE_MENU)
		{
			if(event.action == KeyEvent.ACTION_UP) showSessionMenu()
			return true
		}
		return (::viewModel.isInitialized && dialog == null && !viewModel.userPaused && viewModel.input.dispatchKeyEvent(event)) || super.dispatchKeyEvent(event)
	}
	override fun onGenericMotionEvent(event: MotionEvent) = (::viewModel.isInitialized && dialog == null && !viewModel.userPaused && viewModel.input.onGenericMotionEvent(event)) || super.onGenericMotionEvent(event)
}

enum class TransformMode
{
	FIT,
	STRETCH,
	ZOOM;

	companion object
	{
		fun fromButton(displayModeButtonId: Int)
			= when (displayModeButtonId)
			{
				R.id.display_mode_stretch_button -> STRETCH
				R.id.display_mode_zoom_button -> ZOOM
				else -> FIT
			}
	}
}

class TextureViewTransform(private val videoProfile: ConnectVideoProfile, private val textureView: TextureView)
{
	private val contentWidth : Float get() = videoProfile.width.toFloat()
	private val contentHeight : Float get() = videoProfile.height.toFloat()
	val viewWidth : Float get() = textureView.width.toFloat()
	val viewHeight : Float get() = textureView.height.toFloat()
	private val contentAspect : Float get() =  contentHeight / contentWidth

	fun resolutionFor(mode: TransformMode): Resolution
		= when(mode)
		{
			TransformMode.STRETCH -> strechedResolution
			TransformMode.ZOOM -> zoomedResolution
			TransformMode.FIT -> normalResolution
		}

	private val strechedResolution get() = Resolution(viewWidth, viewHeight)

	private val zoomedResolution get() =
		if(viewHeight > viewWidth * contentAspect)
		{
			val zoomFactor = viewHeight / contentHeight
			Resolution(contentWidth * zoomFactor, viewHeight)
		}
		else
		{
			val zoomFactor = viewWidth / contentWidth
			Resolution(viewWidth, contentHeight * zoomFactor)
		}

	private val normalResolution get() =
		if(viewHeight > viewWidth * contentAspect)
			Resolution(viewWidth, viewWidth * contentAspect)
		else
			Resolution(viewHeight / contentAspect, viewHeight)
}


data class Resolution(val width: Float, val height: Float)

