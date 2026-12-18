/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 * SPDX-License-Identifier: MPL-2.0
 */

package io.openmobilemaps.mapscore.map.loader

import android.content.Context
import android.net.ConnectivityManager
import android.os.Handler
import android.os.Looper
import io.openmobilemaps.mapscore.shared.map.network.NetworkMonitorInterface
import io.openmobilemaps.mapscore.shared.map.network.NetworkMonitorListener
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.awaitClose
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.callbackFlow
import kotlinx.coroutines.flow.flowOn
import kotlinx.coroutines.launch
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicLong

/** Observes connectivity until [scope] is cancelled, even without subscribers. */
class NetworkMonitor internal constructor(
	updates: Flow<Boolean?>,
	private val scope: CoroutineScope
) : NetworkMonitorInterface() {

	constructor(context: Context, scope: CoroutineScope) : this(observe(context.applicationContext), scope)

	private val state = MutableStateFlow<Boolean?>(null)
	/** Null until observed, and after the owning scope stops observation. */
	val isConnected = state.asStateFlow()
	private val subscriptions = ConcurrentHashMap<Long, Job>()
	private val nextId = AtomicLong()

	init {
		val state = state
		scope.launch {
			try {
				updates.collect { state.value = it }
			} finally {
				state.value = null
			}
		}
	}

	override fun getIsConnected(): Boolean? = state.value

	override fun addListener(listener: NetworkMonitorListener): Long {
		val id = nextId.incrementAndGet()
		val job = scope.launch { isConnected.collect { listener.onNetworkChanged(it) } }
		subscriptions[id] = job
		job.invokeOnCompletion { subscriptions.remove(id) }
		return id
	}

	override fun removeListener(subscriptionId: Long) {
		subscriptions.remove(subscriptionId)?.cancel()
	}

	companion object {
		private var shared: NetworkMonitor? = null

		@Synchronized
		fun getShared(context: Context): NetworkMonitor = shared ?: NetworkMonitor(
			context.applicationContext, CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
		).also { shared = it }

		private fun observe(context: Context): Flow<Boolean?> = callbackFlow {
			val manager = context.getSystemService(ConnectivityManager::class.java)
			val callback = NetworkMonitorCallback { trySend(it) }

			// Registration, initial snapshot and callbacks share the main thread.
			// Do not synchronously query capabilities inside onAvailable (Android races).
			manager.registerDefaultNetworkCallback(callback, Handler(Looper.getMainLooper()))
			try {
				callback.currentNetwork = manager.activeNetwork
				callback.update(manager.getNetworkCapabilities(callback.currentNetwork))
				awaitClose()
			} finally {
				manager.unregisterNetworkCallback(callback)
			}
		}.flowOn(Dispatchers.Main.immediate)
	}
}
