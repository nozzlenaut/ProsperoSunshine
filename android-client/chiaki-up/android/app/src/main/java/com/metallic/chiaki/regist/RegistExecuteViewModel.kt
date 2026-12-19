// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.regist

import android.util.Log
import androidx.lifecycle.LiveData
import androidx.lifecycle.MutableLiveData
import androidx.lifecycle.ViewModel
import com.gameblabla.chiaki.common.AppDatabase
import com.gameblabla.chiaki.common.MacAddress
import com.gameblabla.chiaki.common.RegisteredHost
import com.gameblabla.chiaki.common.ext.toLiveData
import com.gameblabla.chiaki.lib.*
import io.reactivex.Single
import io.reactivex.android.schedulers.AndroidSchedulers
import io.reactivex.disposables.CompositeDisposable
import io.reactivex.rxkotlin.addTo
import io.reactivex.schedulers.Schedulers

class RegistExecuteViewModel(val database: AppDatabase): ViewModel()
{
	enum class State
	{
		IDLE,
		RUNNING,
		STOPPED,
		FAILED,
		SUCCESSFUL,
		SUCCESSFUL_DUPLICATE,
	}

	private val _state = MutableLiveData<State>(State.IDLE)
	val state: LiveData<State> get() = _state

	private val log = ChiakiRxLog(ChiakiLog.Level.ALL.value/* and ChiakiLog.Level.VERBOSE.value.inv()*/)
	private var regist: Regist? = null
	@Volatile private var cleared = false

	val logText: LiveData<String> = log.logText.toLiveData()
	@Volatile private var saveFailed = false
	val failureHint: Int get() = if(saveFailed) com.gameblabla.chiaki.R.string.regist_failure_save else log.failureHint

	private val disposable = CompositeDisposable()

	var host: RegistHost? = null
		private set

	private var assignManualHostId: Long? = null
	private var duplicateHostId: Long? = null
	private var saving = false

	fun start(info: RegistInfo, assignManualHostId: Long?)
	{
		if(regist != null)
			return
		try
		{
			this.assignManualHostId = assignManualHostId
			_state.value = State.RUNNING
			regist = Regist(info, log.log, this::registEvent)
		}
		catch(error: CreateError)
		{
			log.log.e("Failed to create Regist: ${error.errorCode}")
			_state.value = State.FAILED
		}
	}

	fun stop()
	{
		regist?.stop()
	}

	private fun registEvent(event: RegistEvent)
	{
		if(cleared) return
		when(event)
		{
			is RegistEventCanceled -> _state.postValue(State.STOPPED)
			is RegistEventFailed -> _state.postValue(State.FAILED)
			is RegistEventSuccess -> registSuccess(event.host)
		}
	}

	private fun registSuccess(host: RegistHost)
	{
		this.host = host
		database.registeredHostDao().getByMac(MacAddress(host.serverMac))
			.subscribeOn(Schedulers.io())
			.observeOn(AndroidSchedulers.mainThread())
			.doOnSuccess {
				duplicateHostId = it.id
				_state.value = State.SUCCESSFUL_DUPLICATE
			}
			.doOnComplete {
				saveHost()
			}
			.subscribe({}, { saveFailed = true; _state.value = State.FAILED })
			.addTo(disposable)
	}

	fun saveHost()
	{
		val host = host ?: return
		if(saving || cleared) return
		saving = true
		_state.value = State.RUNNING
		val assignManualHostId = assignManualHostId
		val dao = database.registeredHostDao()
		val manualHostDao = database.manualHostDao()
		val registeredHost = RegisteredHost(host)
		// Preserve the original row ID on re-pairing so manual hosts do not
		// lose their foreign keys when credentials are updated.
		val save = duplicateHostId?.let { id ->
			dao.update(registeredHost.copy(id = id)).andThen(Single.just(id))
		} ?: dao.insert(registeredHost)
		save
			.let {
				if(assignManualHostId != null)
					it.flatMapCompletable { registeredHostId ->
						manualHostDao.assignRegisteredHost(assignManualHostId, registeredHostId)
					}
				else
					it.ignoreElement()
			}
			.subscribeOn(Schedulers.io())
			.observeOn(AndroidSchedulers.mainThread())
			.subscribe({
				saving = false
				Log.i("RegistExecute", "Registered Host saved in db")
				_state.value = State.SUCCESSFUL
			}, {
				saving = false
				saveFailed = true
				_state.value = State.FAILED
			})
			.addTo(disposable)
	}

	override fun onCleared()
	{
		cleared = true
		disposable.dispose()
		val current = regist
		regist = null
		current?.let {
			it.stop()
			Thread({ it.dispose() }, "Chiaki registration cleanup").start()
		}
		super.onCleared()
	}
}
