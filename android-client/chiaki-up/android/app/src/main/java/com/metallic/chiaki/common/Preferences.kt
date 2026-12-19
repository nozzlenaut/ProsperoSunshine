// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.common

import android.content.Context
import android.content.SharedPreferences
import androidx.annotation.StringRes
import androidx.preference.PreferenceManager
import com.gameblabla.chiaki.R
import com.gameblabla.chiaki.lib.Codec
import com.gameblabla.chiaki.lib.ConnectVideoProfile
import com.gameblabla.chiaki.lib.VideoFPSPreset
import com.gameblabla.chiaki.lib.VideoResolutionPreset
import io.reactivex.Observable
import io.reactivex.subjects.BehaviorSubject
import kotlin.math.max
import kotlin.math.min

class Preferences(context: Context)
{
	enum class Resolution(val value: String, @StringRes val title: Int, val preset: VideoResolutionPreset)
	{
		RES_360P("360p", R.string.preferences_resolution_title_360p, VideoResolutionPreset.RES_360P),
		RES_540P("540p", R.string.preferences_resolution_title_540p, VideoResolutionPreset.RES_540P),
		RES_720P("720p", R.string.preferences_resolution_title_720p, VideoResolutionPreset.RES_720P),
		RES_1080P("1080p", R.string.preferences_resolution_title_1080p, VideoResolutionPreset.RES_1080P),
	}

	enum class FPS(val value: String, @StringRes val title: Int, val preset: VideoFPSPreset)
	{
		FPS_30("30", R.string.preferences_fps_title_30, VideoFPSPreset.FPS_30),
		FPS_60("60", R.string.preferences_fps_title_60, VideoFPSPreset.FPS_60)
	}

	enum class Codec(val value: String, @StringRes val title: Int, val codec: com.gameblabla.chiaki.lib.Codec)
	{
		CODEC_H264("h264", R.string.preferences_codec_title_h264, com.gameblabla.chiaki.lib.Codec.CODEC_H264),
		CODEC_H265("h265", R.string.preferences_codec_title_h265, com.gameblabla.chiaki.lib.Codec.CODEC_H265)
	}

	companion object
	{
		val resolutionDefault = Resolution.RES_720P
		val resolutionAll = Resolution.values()
		val fpsDefault = FPS.FPS_60
		val fpsAll = FPS.values()
		val codecDefault = Codec.CODEC_H265
		val codecAll = Codec.values()
	}

	private val sharedPreferences = PreferenceManager.getDefaultSharedPreferences(context)
	private val sharedPreferenceChangeListener = SharedPreferences.OnSharedPreferenceChangeListener { _, key ->
		when(key)
		{
			resolutionKey -> bitrateAutoSubject.onNext(bitrateAuto)
		}
	}.also { sharedPreferences.registerOnSharedPreferenceChangeListener(it) }

	private val resources = context.resources

	val discoveryEnabledKey get() = resources.getString(R.string.preferences_discovery_enabled_key)
	var discoveryEnabled
		get() = sharedPreferences.getBoolean(discoveryEnabledKey, true)
		set(value) { sharedPreferences.edit().putBoolean(discoveryEnabledKey, value).apply() }

	val onScreenControlsEnabledKey get() = resources.getString(R.string.preferences_on_screen_controls_enabled_key)
	var onScreenControlsEnabled
		get() = sharedPreferences.getBoolean(onScreenControlsEnabledKey, true)
		set(value) { sharedPreferences.edit().putBoolean(onScreenControlsEnabledKey, value).apply() }

	val autoHideTouchControlsKey get() = "auto_hide_touch_controls"
	var autoHideTouchControls
		get() = sharedPreferences.getBoolean(autoHideTouchControlsKey, true)
		set(value) { sharedPreferences.edit().putBoolean(autoHideTouchControlsKey, value).apply() }

	var lastConsoleMac: String?
		get() = sharedPreferences.getString("last_console_mac", null)
		set(value) { sharedPreferences.edit().putString("last_console_mac", value).apply() }

	val touchpadOnlyEnabledKey get() = resources.getString(R.string.preferences_touchpad_only_enabled_key)
	var touchpadOnlyEnabled
		get() = sharedPreferences.getBoolean(touchpadOnlyEnabledKey, false)
		set(value) { sharedPreferences.edit().putBoolean(touchpadOnlyEnabledKey, value).apply() }

	val rumbleEnabledKey get() = resources.getString(R.string.preferences_rumble_enabled_key)
	var rumbleEnabled
		get() = sharedPreferences.getBoolean(rumbleEnabledKey, true)
		set(value) { sharedPreferences.edit().putBoolean(rumbleEnabledKey, value).apply() }

	val motionEnabledKey get() = resources.getString(R.string.preferences_motion_enabled_key)
	var motionEnabled
		get() = sharedPreferences.getBoolean(motionEnabledKey, false)
		set(value) { sharedPreferences.edit().putBoolean(motionEnabledKey, value).apply() }

	val buttonHapticEnabledKey get() = resources.getString(R.string.preferences_button_haptic_enabled_key)
	var buttonHapticEnabled
		get() = sharedPreferences.getBoolean(buttonHapticEnabledKey, true)
		set(value) { sharedPreferences.edit().putBoolean(buttonHapticEnabledKey, value).apply() }

	val logVerboseKey get() = resources.getString(R.string.preferences_log_verbose_key)
	var logVerbose
		get() = sharedPreferences.getBoolean(logVerboseKey, false)
		set(value) { sharedPreferences.edit().putBoolean(logVerboseKey, value).apply() }

	val swapCrossMoonKey get() = resources.getString(R.string.preferences_swap_cross_moon_key)
	var swapCrossMoon
		get() = sharedPreferences.getBoolean(swapCrossMoonKey, false)
		set(value) { sharedPreferences.edit().putBoolean(swapCrossMoonKey, value).apply() }

	val resolutionKey get() = resources.getString(R.string.preferences_resolution_key)
	var resolution
		get() = sharedPreferences.getString(resolutionKey, resolutionDefault.value)?.let { value ->
			Resolution.values().firstOrNull { it.value == value }
		} ?: resolutionDefault
		set(value) { sharedPreferences.edit().putString(resolutionKey, value.value).apply() }

	val fpsKey get() = resources.getString(R.string.preferences_fps_key)
	var fps
		get() = sharedPreferences.getString(fpsKey, fpsDefault.value)?.let { value ->
			FPS.values().firstOrNull { it.value == value }
		}  ?: fpsDefault
		set(value) { sharedPreferences.edit().putString(fpsKey, value.value).apply() }

	fun validateBitrate(bitrate: Int) = max(1000, min(50000, bitrate))
	val bitrateKey get() = resources.getString(R.string.preferences_bitrate_key)
	var bitrate
		get() = sharedPreferences.getInt(bitrateKey, 0).let { if(it == 0) null else validateBitrate(it) }
		set(value) { sharedPreferences.edit().putInt(bitrateKey, if(value != null) validateBitrate(value) else 0).apply() }
	val bitrateAuto get() = videoProfileDefaultBitrate.bitrate
	private val bitrateAutoSubject by lazy { BehaviorSubject.createDefault(bitrateAuto) }
	val bitrateAutoObservable: Observable<Int> get() = bitrateAutoSubject

	val codecKey get() = resources.getString(R.string.preferences_codec_key)
	var codec
		get() = sharedPreferences.getString(codecKey, codecDefault.value)?.let { value ->
			Codec.values().firstOrNull { it.value == value }
		}  ?: codecDefault
		set(value) { sharedPreferences.edit().putString(codecKey, value.value).apply() }

	private val videoProfileDefaultBitrate get() = ConnectVideoProfile.preset(resolution.preset, fps.preset, codec.codec)
	val videoProfile get() = videoProfileDefaultBitrate.let {
		val bitrate = bitrate
		if(bitrate == null)
			it
		else
			it.copy(bitrate = bitrate)
	}

	data class ConsoleProfile(val resolution: Resolution, val fps: FPS, val codec: Codec, val bitrate: Int?)
	private fun profileKey(host: RegisteredHost) = "console_stream_${host.serverMac}_"
	fun consoleProfile(host: RegisteredHost): ConsoleProfile
	{
		val prefix = profileKey(host)
		val resolution = Resolution.values().firstOrNull { it.value == sharedPreferences.getString(prefix + "resolution", null) } ?: this.resolution
		val fps = FPS.values().firstOrNull { it.value == sharedPreferences.getString(prefix + "fps", null) } ?: this.fps
		val codec = if(!host.target.isPS5) Codec.CODEC_H264 else
			Codec.values().firstOrNull { it.value == sharedPreferences.getString(prefix + "codec", null) } ?: this.codec
		val bitrate = if(sharedPreferences.contains(prefix + "bitrate"))
			sharedPreferences.getInt(prefix + "bitrate", 0).takeIf { it > 0 }?.let(::validateBitrate)
		else this.bitrate ?: if(!host.target.isPS5) {
            // Proven G2 LAN profile; keep existing saved global and per-console
            // choices untouched. Other resolutions retain conservative defaults.
            if(resolution == Resolution.RES_720P && fps == FPS.FPS_60) 15000
            else minOf(5000, ConnectVideoProfile.preset(resolution.preset, fps.preset, codec.codec).bitrate)
        } else null
		return ConsoleProfile(resolution, fps, codec, bitrate)
	}

	fun saveConsoleProfile(host: RegisteredHost, profile: ConsoleProfile)
	{
		val prefix = profileKey(host)
		sharedPreferences.edit().putString(prefix + "resolution", profile.resolution.value)
			.putString(prefix + "fps", profile.fps.value)
			.putString(prefix + "codec", if(host.target.isPS5) profile.codec.value else Codec.CODEC_H264.value)
			.putInt(prefix + "bitrate", profile.bitrate?.let(::validateBitrate) ?: 0).apply()
	}

	fun resetConsoleProfile(host: RegisteredHost)
	{
		val prefix = profileKey(host)
		sharedPreferences.edit().remove(prefix+"resolution").remove(prefix+"fps")
			.remove(prefix+"codec").remove(prefix+"bitrate").apply()
	}

	fun videoProfileFor(host: RegisteredHost): ConnectVideoProfile
	{
		val preference = consoleProfile(host)
		val base = ConnectVideoProfile.preset(preference.resolution.preset, preference.fps.preset, preference.codec.codec)
		return base.copy(bitrate = preference.bitrate ?: base.bitrate)
	}

	var statsOverlayEnabled: Boolean
		get() = sharedPreferences.getBoolean("stream_stats_overlay", false)
		set(value) { sharedPreferences.edit().putBoolean("stream_stats_overlay", value).apply() }

}

