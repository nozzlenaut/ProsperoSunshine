// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.regist

import com.gameblabla.chiaki.lib.ChiakiLog
import io.reactivex.Observable
import io.reactivex.subjects.BehaviorSubject
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

class ChiakiRxLog(levelMask: Int)
{
	private val accSubject: BehaviorSubject<String> = BehaviorSubject.create<String>().also {
		it.onNext("")
	}
	private val accMutex = ReentrantLock()
	val logText: Observable<String> get() = accSubject

	// Track the furthest registration stage and explicit console rejection.
	// Do not guess that an arbitrary timeout is a bad PIN.
	@Volatile var failureHint: Int = com.gameblabla.chiaki.R.string.regist_info_failed
		private set

	val log = ChiakiLog(levelMask, callback = { level, text ->
		accMutex.withLock {
			when {
				text.startsWith("Regist starting search") -> failureHint = com.gameblabla.chiaki.R.string.regist_failure_discovery
				text.startsWith("Regist received search response") -> failureHint = com.gameblabla.chiaki.R.string.regist_failure_connect
				text.startsWith("Regist waiting for response") -> failureHint = com.gameblabla.chiaki.R.string.regist_failure_response
				text.startsWith("Reported Application Reason:") && text.contains("probably invalid PIN") -> failureHint = com.gameblabla.chiaki.R.string.regist_failure_pin
				text.startsWith("Reported Application Reason:") && text.contains("Invalid PSN ID") -> failureHint = com.gameblabla.chiaki.R.string.regist_failure_account
				text.startsWith("Reported Application Reason:") && text.contains("RP-Version mismatch") -> failureHint = com.gameblabla.chiaki.R.string.regist_failure_version
			}
			val cur = accSubject.value ?: ""
			accSubject.onNext(cur + (if(cur.isEmpty()) "" else "\n") + ChiakiLog.formatLog(level, text))
		}
	})
}
