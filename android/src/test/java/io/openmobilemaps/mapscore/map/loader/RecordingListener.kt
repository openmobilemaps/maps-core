package io.openmobilemaps.mapscore.map.loader

import io.openmobilemaps.mapscore.shared.map.network.NetworkMonitorListener
import kotlinx.coroutines.channels.Channel

internal class RecordingListener : NetworkMonitorListener() {
	val changes = Channel<Boolean?>(Channel.UNLIMITED)
	override fun onNetworkChanged(isConnected: Boolean?) {
		changes.trySend(isConnected)
	}
}
