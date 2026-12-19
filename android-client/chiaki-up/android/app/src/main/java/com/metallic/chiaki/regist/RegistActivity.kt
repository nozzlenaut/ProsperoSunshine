// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.regist

import android.content.Intent
import android.os.Bundle
import android.util.Base64
import android.view.View
import android.view.Window
import androidx.appcompat.app.AppCompatActivity
import androidx.lifecycle.Observer
import androidx.lifecycle.ViewModelProvider
import com.gameblabla.chiaki.R
import com.gameblabla.chiaki.common.ext.RevealActivity
import com.gameblabla.chiaki.databinding.ActivityRegistBinding
import com.gameblabla.chiaki.lib.RegistInfo
import com.gameblabla.chiaki.lib.Target
import java.lang.IllegalArgumentException

class RegistActivity: AppCompatActivity(), RevealActivity
{
	companion object
	{
		const val EXTRA_HOST = "regist_host"
		const val EXTRA_BROADCAST = "regist_broadcast"
		const val EXTRA_PS5 = "regist_ps5"
		const val EXTRA_ASSIGN_MANUAL_HOST_ID = "assign_manual_host_id"

		private const val PIN_LENGTH = 8

		private const val REQUEST_REGIST = 1
	}

	private lateinit var viewModel: RegistViewModel
	private lateinit var binding: ActivityRegistBinding

	override val revealWindow: Window get() = window
	override val revealIntent: Intent get() = intent
	override val revealRootLayout: View get() = binding.rootLayout

	override fun onCreate(savedInstanceState: Bundle?)
	{
		super.onCreate(savedInstanceState)
		binding = ActivityRegistBinding.inflate(layoutInflater)
		setContentView(binding.root)
		handleReveal()

		viewModel = ViewModelProvider(this).get(RegistViewModel::class.java)

		if(savedInstanceState == null)
		{
			binding.hostEditText.setText(intent.getStringExtra(EXTRA_HOST) ?: "")
			binding.broadcastCheckBox.isChecked = intent.getBooleanExtra(EXTRA_BROADCAST, false)
			if(intent.hasExtra(EXTRA_PS5))
				viewModel.ps4Version.value = if(intent.getBooleanExtra(EXTRA_PS5, false))
					RegistViewModel.ConsoleVersion.PS5 else RegistViewModel.ConsoleVersion.PS4_GE_8
		}
		binding.broadcastCheckBox.setOnCheckedChangeListener { _, checked ->
			if(checked && binding.hostEditText.text.isNullOrBlank())
				binding.hostEditText.setText("255.255.255.255")
			else if(!checked && binding.hostEditText.text.toString() == "255.255.255.255")
				binding.hostEditText.setText("")
		}

		binding.registButton.setOnClickListener { doRegist() }

		binding.ps4VersionRadioGroup.check(when(viewModel.ps4Version.value ?: RegistViewModel.ConsoleVersion.PS4_GE_8) {
			RegistViewModel.ConsoleVersion.PS5 -> R.id.ps5RadioButton
			RegistViewModel.ConsoleVersion.PS4_GE_8 -> R.id.ps4VersionGE8RadioButton
			RegistViewModel.ConsoleVersion.PS4_GE_7 -> R.id.ps4VersionGE7RadioButton
			RegistViewModel.ConsoleVersion.PS4_LT_7 -> R.id.ps4VersionLT7RadioButton
		})

		binding.ps4VersionRadioGroup.setOnCheckedChangeListener { _, checkedId ->
			viewModel.ps4Version.value = when(checkedId)
			{
				R.id.ps5RadioButton -> RegistViewModel.ConsoleVersion.PS5
				R.id.ps4VersionGE8RadioButton -> RegistViewModel.ConsoleVersion.PS4_GE_8
				R.id.ps4VersionGE7RadioButton -> RegistViewModel.ConsoleVersion.PS4_GE_7
				R.id.ps4VersionLT7RadioButton -> RegistViewModel.ConsoleVersion.PS4_LT_7
				else -> RegistViewModel.ConsoleVersion.PS5
			}
		}

		viewModel.ps4Version.observe(this, Observer {
			binding.psnAccountIdHelpGroup.visibility = if(it == RegistViewModel.ConsoleVersion.PS4_LT_7) View.GONE else View.VISIBLE
			binding.psnIdTextInputLayout.hint = getString(when(it!!)
			{
				RegistViewModel.ConsoleVersion.PS4_LT_7 -> R.string.hint_regist_psn_online_id
				else -> R.string.hint_regist_psn_account_id
			})
			binding.pinHelpBeforeTextView.setText(if(it.isPS5) R.string.regist_pin_instructions_ps5_before else R.string.regist_pin_instructions_ps4_before)
			binding.pinHelpNavigationTextView.setText(if(it.isPS5) R.string.regist_pin_instructions_ps5_navigation else R.string.regist_pin_instructions_ps4_navigation)
		})
	}

	// A real console account ID may be supplied in its existing Base64 form or
	// explicitly as an unsigned decimal/hex value. Never invent an account ID.
	private fun parseAccountId(value: String): ByteArray?
	{
		val numeric = when {
			value.startsWith("decimal:", ignoreCase = true) -> value.substringAfter(':').trim().toULongOrNull()
			value.startsWith("0x", ignoreCase = true) -> value.substring(2).toULongOrNull(16)
			else -> null
		}
		if(value.startsWith("decimal:", ignoreCase = true) || value.startsWith("0x", ignoreCase = true))
			return numeric?.let { id -> ByteArray(8) { index -> (id shr (index * 8)).toByte() } }
		return try {
			Base64.decode(value, Base64.DEFAULT).takeIf { it.size == RegistInfo.ACCOUNT_ID_SIZE }
		} catch(e: IllegalArgumentException) { null }
	}

	private fun doRegist()
	{
		val ps4Version = viewModel.ps4Version.value ?: RegistViewModel.ConsoleVersion.PS4_GE_8

		val host = binding.hostEditText.text.toString().trim()
		val broadcast = binding.broadcastCheckBox.isChecked
		val hostValid = host.isNotEmpty() && host.length <= 253 &&
				host.all { it.isLetterOrDigit() || it == '.' || it == '-' } &&
				(broadcast || host != "255.255.255.255")

		val psnId = binding.psnIdEditText.text.toString().trim()
		val psnOnlineId: String? = if(ps4Version == RegistViewModel.ConsoleVersion.PS4_LT_7) psnId else null
		val psnAccountId: ByteArray? =
			if(ps4Version != RegistViewModel.ConsoleVersion.PS4_LT_7)
				parseAccountId(psnId)
			else
				null
		val psnIdValid = when(ps4Version)
		{
			RegistViewModel.ConsoleVersion.PS4_LT_7 -> psnOnlineId?.isNotEmpty() ?: false
			else -> psnAccountId != null && psnAccountId.size == RegistInfo.ACCOUNT_ID_SIZE
		}


		val pin = binding.pinEditText.text.toString()
		val pinValid = pin.length == PIN_LENGTH && pin.all { it in '0'..'9' }

		binding.hostEditText.error = if(!hostValid) getString(R.string.entered_host_invalid) else null
		binding.psnIdEditText.error =
			if(!psnIdValid)
				getString(when(ps4Version)
				{
					RegistViewModel.ConsoleVersion.PS4_LT_7 -> R.string.regist_psn_online_id_invalid
					else -> R.string.regist_psn_account_id_invalid
				})
			else
				null
		binding.pinEditText.error = if(!pinValid) getString(R.string.regist_pin_invalid, PIN_LENGTH) else null

		if(!hostValid || !psnIdValid || !pinValid)
			return

		val target = when(ps4Version)
		{
			RegistViewModel.ConsoleVersion.PS5 -> Target.PS5_1
			RegistViewModel.ConsoleVersion.PS4_GE_8 -> Target.PS4_10
			RegistViewModel.ConsoleVersion.PS4_GE_7 -> Target.PS4_9
			RegistViewModel.ConsoleVersion.PS4_LT_7 -> Target.PS4_8
		}

		val registInfo = RegistInfo(target, host, broadcast, psnOnlineId, psnAccountId, pin.toInt())

		Intent(this, RegistExecuteActivity::class.java).also {
			it.putExtra(RegistExecuteActivity.EXTRA_REGIST_INFO, registInfo)
			if(intent.hasExtra(EXTRA_ASSIGN_MANUAL_HOST_ID))
				it.putExtra(RegistExecuteActivity.EXTRA_ASSIGN_MANUAL_HOST_ID, intent.getLongExtra(EXTRA_ASSIGN_MANUAL_HOST_ID, 0L))
			startActivityForResult(it, REQUEST_REGIST)
		}
	}

	override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?)
	{
		super.onActivityResult(requestCode, resultCode, data)
		if(requestCode == REQUEST_REGIST)
		{
			if(resultCode == RESULT_OK) finish()
			else if(resultCode == RegistExecuteActivity.RESULT_FAILED)
			{
				// Never silently reuse a PIN from a failed registration attempt.
				binding.pinEditText.text?.clear()
				binding.pinEditText.requestFocus()
			}
		}
	}
}
