// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.session

import android.content.Context
import android.hardware.*
import android.hardware.input.InputManager
import android.os.Handler
import android.os.Looper
import android.view.*
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleObserver
import androidx.lifecycle.LifecycleOwner
import androidx.lifecycle.OnLifecycleEvent
import com.gameblabla.chiaki.common.Preferences
import com.gameblabla.chiaki.lib.ControllerState
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.sqrt

class StreamInput(val context: Context, val preferences: Preferences)
{
	var controllerStateChangedCallback: ((ControllerState) -> Unit)? = null
	var activeControllerChangedCallback: ((Int?) -> Unit)? = null

	// Track each connected controller independently. Removing one must not leave
	// its buttons pressed or erase the state of a different controller.
	private data class Physical(val keys: ControllerState = ControllerState(),
	                            val axes: ControllerState = ControllerState())
	private val physical = mutableMapOf<Int, Physical>()
	var activeControllerId: Int? = null
		private set
	private fun selectController(id: Int?)
	{
		if(activeControllerId != id)
		{
			activeControllerId = id
			activeControllerChangedCallback?.invoke(id)
		}
	}

	val controllerState: ControllerState get()
	{
		var state = sensorControllerState.copy()
		orientationReference?.let { reference ->
			// Apply the inverse of the calibrated orientation to the current quaternion.
			val ax = -reference[0]; val ay = -reference[1]; val az = -reference[2]; val aw = reference[3]
			val bx = state.orientX; val by = state.orientY; val bz = state.orientZ; val bw = state.orientW
			state.orientX = aw*bx + ax*bw + ay*bz - az*by
			state.orientY = aw*by - ax*bz + ay*bw + az*bx
			state.orientZ = aw*bz + ax*by - ay*bx + az*bw
			state.orientW = aw*bw - ax*bx - ay*by - az*bz
		}
		val windowManager = context.getSystemService(Context.WINDOW_SERVICE) as WindowManager
		@Suppress("DEPRECATION")
		when(windowManager.defaultDisplay.rotation)
		{
			Surface.ROTATION_90, Surface.ROTATION_180 -> {
				state.accelX *= -1.0f
				state.accelZ *= -1.0f
				state.gyroX *= -1.0f
				state.gyroZ *= -1.0f
				state.orientX *= -1.0f
				state.orientZ *= -1.0f
			}
		}
		for(device in physical.values)
		{
			val combined = device.keys or device.axes
			// An analog trigger takes priority while it reports a value; retain
			// digital fallback for controllers that send key events only.
			if(device.axes.l2State > 0U) combined.l2State = device.axes.l2State
			if(device.axes.r2State > 0U) combined.r2State = device.axes.r2State
			state = state or combined
		}
		return state or touchControllerState
	}

	private var sensorControllerState = ControllerState()
	private var orientationReference: FloatArray? = null
	private var orientationAvailable = false

	fun recenterMotion(): Boolean
	{
		if(!orientationAvailable) return false
		val q = floatArrayOf(sensorControllerState.orientX, sensorControllerState.orientY,
			sensorControllerState.orientZ, sensorControllerState.orientW)
		val length = sqrt(q.fold(0f) { sum, value -> sum + value*value })
		if(!length.isFinite() || length < 0.001f) return false
		orientationReference = FloatArray(4) { q[it]/length }
		controllerStateUpdated()
		return true
	}
	var touchControllerState = ControllerState()
		set(value)
		{
			field = value
			controllerStateUpdated()
		}

	private val main = Handler(Looper.getMainLooper())
	private val inputManager = context.getSystemService(Context.INPUT_SERVICE) as InputManager
	private var observing = false
	private var sensorsRunning = false
	private val swapCrossMoon = preferences.swapCrossMoon
	private val sensorPublish = Runnable {
		if(sensorsRunning) controllerStateUpdated()
	}
	private var sensorPublishPending = false
	private val publishMotion = Runnable {
		sensorPublishPending = false
		sensorPublish.run()
	}
	private fun scheduleMotion()
	{
		if(!sensorPublishPending)
		{
			sensorPublishPending = true
			// Sensor-only events are coalesced; physical button edges still publish immediately.
			main.postDelayed(publishMotion, 16L)
		}
	}

	private val sensorEventListener = object: SensorEventListener {
		override fun onSensorChanged(event: SensorEvent)
		{
			if(!sensorsRunning || event.values.size < 3 || event.values.any { !it.isFinite() })
				return
			when(event.sensor.type)
			{
				Sensor.TYPE_ACCELEROMETER -> {
					sensorControllerState.accelX = event.values[1] / SensorManager.GRAVITY_EARTH
					sensorControllerState.accelY = event.values[2] / SensorManager.GRAVITY_EARTH
					sensorControllerState.accelZ = event.values[0] / SensorManager.GRAVITY_EARTH
				}
				Sensor.TYPE_GYROSCOPE -> {
					sensorControllerState.gyroX = event.values[1]
					sensorControllerState.gyroY = event.values[2]
					sensorControllerState.gyroZ = event.values[0]
				}
				Sensor.TYPE_ROTATION_VECTOR -> {
					val q = FloatArray(4)
					SensorManager.getQuaternionFromVector(q, event.values)
					if(q.any { !it.isFinite() }) return
					sensorControllerState.orientX = q[2]
					sensorControllerState.orientY = q[3]
					sensorControllerState.orientZ = q[1]
					sensorControllerState.orientW = q[0]
					orientationAvailable = true
				}
				else -> return
			}
			scheduleMotion()
		}
		override fun onAccuracyChanged(sensor: Sensor, accuracy: Int) {}
	}

	// Presence is independent of the last controller that sent a button event.
	var controllerPresenceChanged: ((Boolean) -> Unit)? = null
	fun refreshControllerPresence()
	{
		val present = inputManager.inputDeviceIds.any { id ->
			val device = inputManager.getInputDevice(id) ?: return@any false
			!device.isVirtual && (device.supportsSource(InputDevice.SOURCE_GAMEPAD) ||
				device.supportsSource(InputDevice.SOURCE_JOYSTICK))
		}
		controllerPresenceChanged?.invoke(present)
	}

	private val deviceListener = object: InputManager.InputDeviceListener {
		override fun onInputDeviceAdded(deviceId: Int) = refreshControllerPresence()
		override fun onInputDeviceChanged(deviceId: Int) = onInputDeviceRemoved(deviceId)
		override fun onInputDeviceRemoved(deviceId: Int)
		{
			physical.remove(deviceId)
			if(activeControllerId == deviceId)
				selectController(null)
			controllerStateUpdated()
			refreshControllerPresence()
		}
	}

	private val lifecycleObserver = object: LifecycleObserver {
		@OnLifecycleEvent(Lifecycle.Event.ON_RESUME)
		fun onResume()
		{
			if(!observing)
			{
				observing = true
				inputManager.registerInputDeviceListener(deviceListener, main)
				refreshControllerPresence()
			}
			if(preferences.motionEnabled && !sensorsRunning)
			{
				sensorsRunning = true
				val manager = context.getSystemService(Context.SENSOR_SERVICE) as SensorManager
				listOfNotNull(manager.getDefaultSensor(Sensor.TYPE_ACCELEROMETER),
					manager.getDefaultSensor(Sensor.TYPE_GYROSCOPE),
					manager.getDefaultSensor(Sensor.TYPE_ROTATION_VECTOR)).forEach {
					manager.registerListener(sensorEventListener, it, 8000, main)
				}
			}
		}

		@OnLifecycleEvent(Lifecycle.Event.ON_PAUSE)
		fun onPause()
		{
			if(observing) inputManager.unregisterInputDeviceListener(deviceListener)
			observing = false
			sensorsRunning = false
			val manager = context.getSystemService(Context.SENSOR_SERVICE) as SensorManager
			manager.unregisterListener(sensorEventListener)
			main.removeCallbacks(publishMotion)
			sensorPublishPending = false
			sensorControllerState = ControllerState()
			orientationReference = null
			orientationAvailable = false
			clearPhysicalState()
		}
	}

	fun observe(lifecycleOwner: LifecycleOwner) = lifecycleOwner.lifecycle.addObserver(lifecycleObserver)

	fun clearPhysicalState()
	{
		physical.clear()
		// Clear touch state too: interrupted gestures need not deliver a release.
		touchControllerState = ControllerState()
		selectController(null)
	}

	private var lastPublished: ControllerState? = null
	private fun controllerStateUpdated()
	{
		val state = controllerState
		if(state == lastPublished) return
		lastPublished = state.copy(touches = state.touches.map { it.copy() }.toTypedArray())
		controllerStateChangedCallback?.invoke(state)
	}

	private fun controllerSource(source: Int) =
		source and InputDevice.SOURCE_GAMEPAD == InputDevice.SOURCE_GAMEPAD ||
				source and InputDevice.SOURCE_DPAD == InputDevice.SOURCE_DPAD ||
				source and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK

	fun dispatchKeyEvent(event: KeyEvent): Boolean
	{
		if((!controllerSource(event.source) && event.device?.let { controllerSource(it.sources) } != true) ||
			(event.action != KeyEvent.ACTION_DOWN && event.action != KeyEvent.ACTION_UP))
			return false
		val pressed = event.action == KeyEvent.ACTION_DOWN
		val keys = physical.getOrPut(event.deviceId) { Physical() }.keys
		when(event.keyCode)
		{
			KeyEvent.KEYCODE_BUTTON_L2 -> keys.l2State = if(pressed) UByte.MAX_VALUE else 0U
			KeyEvent.KEYCODE_BUTTON_R2 -> keys.r2State = if(pressed) UByte.MAX_VALUE else 0U
			else -> {
				val mask = when(event.keyCode)
				{
					KeyEvent.KEYCODE_DPAD_LEFT -> ControllerState.BUTTON_DPAD_LEFT
					KeyEvent.KEYCODE_DPAD_RIGHT -> ControllerState.BUTTON_DPAD_RIGHT
					KeyEvent.KEYCODE_DPAD_UP -> ControllerState.BUTTON_DPAD_UP
					KeyEvent.KEYCODE_DPAD_DOWN -> ControllerState.BUTTON_DPAD_DOWN
					KeyEvent.KEYCODE_BUTTON_A -> if(swapCrossMoon) ControllerState.BUTTON_MOON else ControllerState.BUTTON_CROSS
					KeyEvent.KEYCODE_BUTTON_B -> if(swapCrossMoon) ControllerState.BUTTON_CROSS else ControllerState.BUTTON_MOON
					KeyEvent.KEYCODE_BUTTON_X -> if(swapCrossMoon) ControllerState.BUTTON_PYRAMID else ControllerState.BUTTON_BOX
					KeyEvent.KEYCODE_BUTTON_Y -> if(swapCrossMoon) ControllerState.BUTTON_BOX else ControllerState.BUTTON_PYRAMID
					KeyEvent.KEYCODE_BUTTON_L1 -> ControllerState.BUTTON_L1
					KeyEvent.KEYCODE_BUTTON_R1 -> ControllerState.BUTTON_R1
					KeyEvent.KEYCODE_BUTTON_THUMBL -> ControllerState.BUTTON_L3
					KeyEvent.KEYCODE_BUTTON_THUMBR -> ControllerState.BUTTON_R3
					KeyEvent.KEYCODE_BUTTON_SELECT -> ControllerState.BUTTON_SHARE
					KeyEvent.KEYCODE_BUTTON_START -> ControllerState.BUTTON_OPTIONS
					KeyEvent.KEYCODE_BUTTON_C, KeyEvent.KEYCODE_BUTTON_MODE -> ControllerState.BUTTON_PS
					else -> return false
				}
				keys.buttons = if(pressed) keys.buttons or mask else keys.buttons and mask.inv()
			}
		}
		selectController(event.deviceId)
		controllerStateUpdated()
		return true
	}

	// Use the device's advertised range, including its hardware dead zone.
	// Do not wrap out-of-range or NaN values when converting to integer axes.
	private fun range(event: MotionEvent, axis: Int) =
		event.device?.getMotionRange(axis, event.source) ?: event.device?.getMotionRange(axis)

	private fun signed(event: MotionEvent, axis: Int): Float
	{
		val r = range(event, axis) ?: return 0f
		val value = event.getAxisValue(axis)
		if(!value.isFinite() || !r.min.isFinite() || !r.max.isFinite() || r.max <= r.min)
			return 0f
		val center = if(r.min < 0f && r.max > 0f) 0f else (r.min + r.max) / 2f
		val delta = value - center
		val extent = if(delta < 0f) center - r.min else r.max - center
		val dead = max(if(r.flat.isFinite()) r.flat else 0f, extent * 0.04f).coerceAtMost(extent * 0.5f)
		if(extent <= 0f || abs(delta) <= dead) return 0f
		val normalized = ((abs(delta) - dead) / (extent - dead)).coerceIn(0f, 1f)
		return if(delta < 0f) -normalized else normalized
	}

	private fun trigger(event: MotionEvent, vararg axes: Int): UByte
	{
		for(axis in axes)
		{
			val r = range(event, axis) ?: continue
			val value = event.getAxisValue(axis)
			val span = r.max - r.min
			if(!value.isFinite() || !span.isFinite() || span <= 0f) continue
			val normalized = ((value - r.min) / span).coerceIn(0f, 1f)
			val flat = if(r.flat.isFinite()) (r.flat / span).coerceIn(0f, 0.2f) else 0f
			return (if(normalized <= flat) 0f else (normalized-flat)/(1f-flat))
				.times(255f).toInt().coerceIn(0, 255).toUByte()
		}
		return 0U
	}

	fun onGenericMotionEvent(event: MotionEvent): Boolean
	{
		if(event.actionMasked != MotionEvent.ACTION_MOVE ||
			event.source and InputDevice.SOURCE_CLASS_JOYSTICK != InputDevice.SOURCE_CLASS_JOYSTICK)
			return false
		fun Float.asAxis() = (this * 32767f).toInt().coerceIn(-32767, 32767).toShort()
		val axes = physical.getOrPut(event.deviceId) { Physical() }.axes
		axes.leftX = signed(event, MotionEvent.AXIS_X).asAxis()
		axes.leftY = signed(event, MotionEvent.AXIS_Y).asAxis()

		// Android controllers may expose the right stick as Z/RZ or RX/RY.
		val rx = range(event, MotionEvent.AXIS_RX)
		val ry = range(event, MotionEvent.AXIS_RY)
		val z = range(event, MotionEvent.AXIS_Z)
		val rz = range(event, MotionEvent.AXIS_RZ)
		val standardPair = z != null && rz != null && z.min < 0f && rz.min < 0f
		val useRxRy = !standardPair && rx != null && ry != null && rx.min < 0f && ry.min < 0f
		axes.rightX = signed(event, if(useRxRy) MotionEvent.AXIS_RX else MotionEvent.AXIS_Z).asAxis()
		axes.rightY = signed(event, if(useRxRy) MotionEvent.AXIS_RY else MotionEvent.AXIS_RZ).asAxis()
		val alternativeLeft = if(useRxRy && range(event, MotionEvent.AXIS_Z)?.min == 0f) MotionEvent.AXIS_Z else MotionEvent.AXIS_LTRIGGER
		val alternativeRight = if(useRxRy && range(event, MotionEvent.AXIS_RZ)?.min == 0f) MotionEvent.AXIS_RZ else MotionEvent.AXIS_RTRIGGER
		axes.l2State = trigger(event, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE, alternativeLeft)
		axes.r2State = trigger(event, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS, alternativeRight)
		val x = signed(event, MotionEvent.AXIS_HAT_X)
		val y = signed(event, MotionEvent.AXIS_HAT_Y)
		axes.buttons = (if(x > 0.5f) ControllerState.BUTTON_DPAD_RIGHT else 0U) or
			(if(x < -0.5f) ControllerState.BUTTON_DPAD_LEFT else 0U) or
			(if(y > 0.5f) ControllerState.BUTTON_DPAD_DOWN else 0U) or
			(if(y < -0.5f) ControllerState.BUTTON_DPAD_UP else 0U)
		selectController(event.deviceId)
		controllerStateUpdated()
		return true
	}
}
