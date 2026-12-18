package io.openmobilemaps.mapscore.map.loader

import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.yield
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class NetworkMonitorTest {
	@Test
	fun subscriptionsAndCleanup(): Unit = runBlocking {
		withTimeout(5_000) {
			val owner = Job(coroutineContext[Job])
			val upstream = MutableStateFlow<Boolean?>(null)
			val monitor = NetworkMonitor(upstream, CoroutineScope(coroutineContext + owner))
			val listener = RecordingListener()
			val subscription = monitor.addListener(listener)
			try {
				assertNull(monitor.getIsConnected())
				assertNull(listener.changes.receive())
				upstream.subscriptionCount.first { it == 1 }
				upstream.value = false
				assertEquals(false, listener.changes.receive())
				upstream.value = true
				assertEquals(true, listener.changes.receive())
				assertEquals(true, monitor.getIsConnected())
				assertEquals(true, monitor.isConnected.value)
				upstream.value = true
				yield()
				assertTrue(listener.changes.tryReceive().isFailure)

				val late = RecordingListener()
				val lateSubscription = monitor.addListener(late)
				assertEquals(true, late.changes.receive())
				monitor.removeListener(subscription)
				upstream.value = false
				assertEquals(false, late.changes.receive())
				upstream.value = true
				assertEquals(true, late.changes.receive())
				assertTrue(listener.changes.tryReceive().isFailure)
				monitor.removeListener(lateSubscription)
				assertEquals(1, upstream.subscriptionCount.value)
				owner.cancelAndJoin()
				assertEquals(0, upstream.subscriptionCount.value)
				assertNull(monitor.getIsConnected())
			} finally {
				owner.cancelAndJoin()
			}
		}
	}
}
