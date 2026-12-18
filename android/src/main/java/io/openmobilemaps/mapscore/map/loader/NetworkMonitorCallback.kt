/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 * SPDX-License-Identifier: MPL-2.0
 */

package io.openmobilemaps.mapscore.map.loader

import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities

internal class NetworkMonitorCallback(private val send: (Boolean) -> Unit) : ConnectivityManager.NetworkCallback() {

	var currentNetwork: Network? = null

	override fun onAvailable(network: Network) {
		currentNetwork = network
		// Wait for capabilities; availability alone includes captive portals.
	}

	override fun onCapabilitiesChanged(network: Network, capabilities: NetworkCapabilities) {
		if (network == currentNetwork) update(capabilities)
	}

	override fun onLost(network: Network) {
		if (network == currentNetwork) {
			currentNetwork = null
			send(false)
		}
	}

	fun update(capabilities: NetworkCapabilities?) {
		send(capabilities?.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET) == true &&
			capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED))
	}
}
