// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.stream

import android.app.Application
import android.content.Context
import androidx.lifecycle.*
import com.gameblabla.chiaki.common.LogManager
import com.gameblabla.chiaki.session.StreamSession
import com.gameblabla.chiaki.common.Preferences
import com.gameblabla.chiaki.lib.*
import com.gameblabla.chiaki.session.StreamInput

class StreamViewModel(val application: Application, val connectInfo: ConnectInfo): ViewModel()
{
	val preferences = Preferences(application)
	val logManager = LogManager(application)

	val input = StreamInput(application, preferences)
	val session = StreamSession(connectInfo, logManager, preferences.logVerbose, input)

	var userPaused = false
	private var controllerPresent = false
	private var controlsOverride = false

	private var _onScreenControlsEnabled = MutableLiveData<Boolean>(preferences.onScreenControlsEnabled)
	val onScreenControlsEnabled: LiveData<Boolean> get() = _onScreenControlsEnabled

	private var _touchpadOnlyEnabled = MutableLiveData<Boolean>(preferences.touchpadOnlyEnabled)
	val touchpadOnlyEnabled: LiveData<Boolean> get() = _touchpadOnlyEnabled

	override fun onCleared()
	{
		super.onCleared()
		session.close()
	}

	fun updateControllerPresence(present: Boolean)
	{
		controllerPresent = present
		updateTouchControls()
	}

	private fun updateTouchControls()
	{
		val full = preferences.onScreenControlsEnabled &&
			!(preferences.autoHideTouchControls && controllerPresent && !controlsOverride)
		_onScreenControlsEnabled.value = full
		_touchpadOnlyEnabled.value = !full && preferences.touchpadOnlyEnabled
	}

	fun setOnScreenControlsEnabled(enabled: Boolean)
	{
		controlsOverride = true
		preferences.onScreenControlsEnabled = enabled
		if(enabled) preferences.touchpadOnlyEnabled = false
		updateTouchControls()
	}

	fun setTouchpadOnlyEnabled(enabled: Boolean)
	{
		controlsOverride = true
		preferences.touchpadOnlyEnabled = enabled
		if(enabled) preferences.onScreenControlsEnabled = false
		updateTouchControls()
	}
}
