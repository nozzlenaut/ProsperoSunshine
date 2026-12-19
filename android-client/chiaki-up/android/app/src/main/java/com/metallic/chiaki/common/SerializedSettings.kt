// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.gameblabla.chiaki.common

import android.app.Activity
import android.net.Uri
import android.util.Base64
import androidx.room.*
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.gameblabla.chiaki.R
import com.gameblabla.chiaki.lib.Target
import com.squareup.moshi.*
import com.squareup.moshi.kotlin.reflect.KotlinJsonAdapterFactory
import io.reactivex.Completable
import io.reactivex.Flowable
import io.reactivex.Single
import io.reactivex.android.schedulers.AndroidSchedulers
import io.reactivex.disposables.CompositeDisposable
import io.reactivex.disposables.Disposable
import io.reactivex.rxkotlin.Singles
import io.reactivex.rxkotlin.addTo
import io.reactivex.schedulers.Schedulers
import okio.Buffer
import java.io.IOException

@JsonClass(generateAdapter = false)
class SerializedRegisteredHost(
	@Json(name = "target") val target: Target,
	@Json(name = "ap_ssid") val apSsid: String?,
	@Json(name = "ap_bssid") val apBssid: String?,
	@Json(name = "ap_key") val apKey: String?,
	@Json(name = "ap_name") val apName: String?,
	@Json(name = "server_mac") val serverMac: MacAddress,
	@Json(name = "server_nickname") val serverNickname: String?,
	@Json(name = "rp_regist_key") val rpRegistKey: ByteArray,
	@Json(name = "rp_key_type") val rpKeyType: Int,
	@Json(name = "rp_key") val rpKey: ByteArray
){
	constructor(registeredHost: RegisteredHost) : this(
		registeredHost.target,
		registeredHost.apSsid,
		registeredHost.apBssid,
		registeredHost.apKey,
		registeredHost.apName,
		registeredHost.serverMac,
		registeredHost.serverNickname,
		registeredHost.rpRegistKey,
		registeredHost.rpKeyType,
		registeredHost.rpKey
	)
}

@JsonClass(generateAdapter = false)
class SerializedManualHost(
	@Json(name = "host") val host: String,
	@Json(name = "server_mac") val serverMac: MacAddress?
)

@JsonClass(generateAdapter = false)
data class SerializedSettings(
	@Json(name = "registered_hosts") val registeredHosts: List<SerializedRegisteredHost>,
	@Json(name = "manual_hosts") val manualHosts: List<SerializedManualHost>
)
{
	companion object
	{
		fun fromDatabase(db: AppDatabase) = Singles.zip(
			db.registeredHostDao().getAll().firstOrError(),
			db.manualHostDao().getAll().firstOrError()
		) { registeredHosts, manualHosts ->
			SerializedSettings(
				registeredHosts.distinctBy { it.serverMac }.map { SerializedRegisteredHost(it) },
				manualHosts.distinctBy { it.host }.map { manualHost ->
					SerializedManualHost(
						manualHost.host,
						manualHost.registeredHost?.let { registeredHostId ->
							registeredHosts.firstOrNull { it.id == registeredHostId }
						}?.serverMac
					)
				})
		}
	}
}

private class ByteArrayJsonAdapter
{
	@ToJson fun toJson(byteArray: ByteArray) = Base64.encodeToString(byteArray, Base64.NO_WRAP)
	@FromJson fun fromJson(string: String) = Base64.decode(string, Base64.DEFAULT)
}

private fun moshi() =
	Moshi.Builder()
	.add(MacAddressJsonAdapter())
	.add(ByteArrayJsonAdapter())
	.addLast(KotlinJsonAdapterFactory())
	.build()

private fun Moshi.serializedSettingsAdapter() =
	adapter(SerializedSettings::class.java)
	.serializeNulls()

private const val KEY_FORMAT = "format"
private const val FORMAT = "chiaki-settings"
private const val KEY_VERSION = "version"
private const val VERSION = 2
private const val KEY_SETTINGS = "settings"

fun exportAllSettings(db: AppDatabase) = SerializedSettings.fromDatabase(db)
	.subscribeOn(Schedulers.io())
	.map {
		val buffer = Buffer()
		val writer = JsonWriter.of(buffer)
		val adapter = moshi().serializedSettingsAdapter()
		writer.indent = "  "
		writer.
			beginObject()
			.name(KEY_FORMAT).value(FORMAT)
			.name(KEY_VERSION).value(VERSION)
		writer.name(KEY_SETTINGS)
		adapter.toJson(writer, it)
		writer.endObject()
		buffer.readUtf8()
	}

// Explicit document export avoids leaving a plaintext pairing-key file in our cache.
fun exportSettingsToUri(activity: Activity, uri: Uri): Disposable
{
	return exportAllSettings(getDatabase(activity))
		.map { json ->
			val bytes = json.toByteArray(Charsets.UTF_8)
			require(bytes.size <= MAX_SETTINGS_BYTES)
			activity.contentResolver.openOutputStream(uri, "wt")?.use {
				it.write(bytes)
			} ?: throw IOException("Unable to open selected document")
			true
		}
		.observeOn(AndroidSchedulers.mainThread())
		.subscribe({
			if(!activity.isFinishing && !activity.isDestroyed)
				android.widget.Toast.makeText(activity, R.string.settings_export_complete, android.widget.Toast.LENGTH_SHORT).show()
		}, {
			if(!activity.isFinishing && !activity.isDestroyed)
				MaterialAlertDialogBuilder(activity).setMessage(R.string.settings_export_failed)
					.setPositiveButton(android.R.string.ok, null).show()
		})
}

private const val MAX_SETTINGS_BYTES = 1024 * 1024
private const val MAX_HOSTS = 256

private fun validateSettings(settings: SerializedSettings): SerializedSettings
{
	require(settings.registeredHosts.size <= MAX_HOSTS && settings.manualHosts.size <= MAX_HOSTS)
	require(settings.registeredHosts.map { it.serverMac }.distinct().size == settings.registeredHosts.size)
	require(settings.manualHosts.map { it.host }.distinct().size == settings.manualHosts.size)
	for(host in settings.registeredHosts)
	{
		require(host.rpRegistKey.size == 16 && host.rpKey.size == 16)
		require(host.serverMac.value != 0L && host.serverMac.value != 0xffffffffffffL)
		require(listOf(host.apSsid, host.apBssid, host.apKey, host.apName, host.serverNickname)
			.all { it == null || (it.length <= 256 && it.none(Char::isISOControl)) })
	}
	for(host in settings.manualHosts)
		require(host.host.isNotBlank() && host.host.length <= 253 &&
			host.host.none { it.isWhitespace() || it.isISOControl() || it == '/' || it == '@' })
	return settings
}

private fun readSettings(activity: Activity, uri: Uri): SerializedSettings
{
	// Content providers are untrusted. Bound the read before parsing, and close on any error.
	val buffer = Buffer()
	activity.contentResolver.openInputStream(uri)?.use { input ->
		val block = ByteArray(8192)
		var count = 0
		while(true)
		{
			val n = input.read(block)
			if(n < 0) break
			if(n == 0) throw IOException("Empty read")
			count += n
			if(count > MAX_SETTINGS_BYTES) throw IOException("Settings file too large")
			buffer.write(block, 0, n)
		}
	} ?: throw IOException("Unable to open document")

	val reader = JsonReader.of(buffer)
	var format: String? = null
	var version: Int? = null
	var settingsValue: Any? = null
	val seen = mutableSetOf<String>()
	reader.beginObject()
	while(reader.hasNext())
	{
		val name = reader.nextName()
		require(seen.add(name))
		when(name)
		{
			KEY_FORMAT -> format = reader.nextString()
			KEY_VERSION -> version = reader.nextInt()
			KEY_SETTINGS -> settingsValue = reader.readJsonValue()
			else -> reader.skipValue()
		}
	}
	reader.endObject()
	require(reader.peek() == JsonReader.Token.END_DOCUMENT)
	require(format == FORMAT && version == VERSION && settingsValue != null)
	val settings = moshi().serializedSettingsAdapter().fromJsonValue(settingsValue)
		?: throw JsonDataException("Missing settings")
	return validateSettings(settings)
}

fun importSettingsFromUri(activity: Activity, uri: Uri, disposable: CompositeDisposable)
{
	fun loadFail()
	{
		// Do not display or log JSON parser errors (they can contain credential values).
		if(!activity.isFinishing && !activity.isDestroyed)
			MaterialAlertDialogBuilder(activity)
				.setMessage(R.string.settings_import_invalid)
				.setPositiveButton(android.R.string.ok, null).show()
	}

	Single.fromCallable { readSettings(activity, uri) }
		.subscribeOn(Schedulers.io())
		.observeOn(AndroidSchedulers.mainThread())
		.subscribe({ settings ->
			if(activity.isFinishing || activity.isDestroyed) return@subscribe
			MaterialAlertDialogBuilder(activity)
				.setTitle(R.string.alert_title_import)
				.setMessage(activity.getString(R.string.settings_import_confirm,
					settings.registeredHosts.size, settings.manualHosts.size))
				.setNegativeButton(R.string.action_import_cancel, null)
				.setPositiveButton(R.string.action_import_import) { _, _ ->
					getDatabase(activity).importDao().importCompletable(settings)
						.subscribeOn(Schedulers.io())
						.observeOn(AndroidSchedulers.mainThread())
						.subscribe({
							if(!activity.isFinishing && !activity.isDestroyed)
								android.widget.Toast.makeText(activity, R.string.settings_import_complete, android.widget.Toast.LENGTH_SHORT).show()
						}, { loadFail() }).addTo(disposable)
				}.show()
		}, { loadFail() }).addTo(disposable)
}

@Dao
abstract class ImportDao
{
	@Insert
	abstract fun insertRegisteredHosts(hosts: List<RegisteredHost>)

	@Insert
	abstract fun insertManualHosts(hosts: List<ManualHost>)

	class IdWithMac(val id: Long, val mac: MacAddress)

	@Query("SELECT id, server_mac AS mac FROM registered_host WHERE server_mac IN (:macs)")
	abstract fun registeredHostsByMac(macs: List<MacAddress>): List<IdWithMac>

	@Query("SELECT host FROM manual_host")
	abstract fun existingManualAddresses(): List<String>

	@Transaction
	fun import(settings: SerializedSettings)
	{
		// Merge only new hosts. Never replace a local identity or break manual-host foreign keys.
		val importedMacs = settings.registeredHosts.map { it.serverMac }
		val existingMacs = if(importedMacs.isEmpty()) emptySet() else
			registeredHostsByMac(importedMacs).map { it.mac }.toSet()
		insertRegisteredHosts(
			settings.registeredHosts.filter { it.serverMac !in existingMacs }.map {
				RegisteredHost(
					target = it.target,
					apSsid = it.apSsid,
					apBssid = it.apBssid,
					apKey = it.apKey,
					apName = it.apName,
					serverMac = it.serverMac,
					serverNickname = it.serverNickname,
					rpRegistKey = it.rpRegistKey,
					rpKeyType = it.rpKeyType,
					rpKey = it.rpKey
				)
		})

		val macs = settings.manualHosts.mapNotNull { it.serverMac }
		val idMacs =
			if(macs.isNotEmpty())
				registeredHostsByMac(macs)
			else
				listOf()

		val existingAddresses = existingManualAddresses().toSet()
		insertManualHosts(
			settings.manualHosts.filter { it.host !in existingAddresses }.map {
				ManualHost(
					host = it.host,
					registeredHost = idMacs.firstOrNull { regHost -> regHost.mac == it.serverMac }?.id
				)
		})
	}
}

private fun ImportDao.importCompletable(settings: SerializedSettings) = Completable.fromCallable { import(settings) }
