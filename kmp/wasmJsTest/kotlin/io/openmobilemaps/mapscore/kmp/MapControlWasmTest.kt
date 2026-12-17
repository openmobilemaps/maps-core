@file:OptIn(kotlin.js.ExperimentalWasmJsInterop::class)
package io.openmobilemaps.mapscore.kmp

import kotlin.js.*
import kotlin.test.*

private fun cameraNative(): JsAny = js("({ zoom: 1, getCamera() { return this; }, setZoom(z) { this.zoom = z; }, getZoom() { return this.zoom; }, moveToCenterPosition(c) { this.center = c; }, setCallbackHandler(c) { this.callback = c; } })")
private fun same(a: JsAny?, b: JsAny?): Boolean = js("a === b")
private fun bigint(value: JsAny?): Boolean = js("typeof value === 'bigint'")
private fun callbackIsUndefined(value: JsAny): Boolean = js("value.callback === undefined")
private fun moduleNative(): JsAny = js("({ MapInterface: { createWithOpenGl(config, scheduler, density, is3d) { return { is3d() { return is3d; } }; } } })")
private fun mapConfigNative(): JsAny = js("({ mapCoordinateSystem: { identifier: 4326, unitToScreenMeterFactor: 1, bounds: { topLeft: { systemIdentifier: 4326, x: -180, y: 90, z: 0 }, bottomRight: { systemIdentifier: 4326, x: 180, y: -90, z: 0 } } } })")

class MapControlWasmTest {
    @Test fun cameraAndRecordsCrossTheWasmBoundary() {
        val native = cameraNative()
        val map = KMMapInterfaceFromJs(native)
        map.getCamera().setZoom(54321.0, false)
        assertEquals(54321.0, map.getCamera().getZoom())
        map.getCamera().moveToCenterPosition(KMCoord(4326, 8.5, 47.3, 0.0), false)
        val center = KMCoordFromJs(KMDjinniWasm.get(native, "center"))
        assertEquals(8.5, center.x)
        assertEquals(4326, center.systemIdentifier)
    }
    @Test fun callbackIdentitySurvivesRepeatedConversions() {
        var count = 0
        val callback = object : KMMapCallbackInterface {
            override fun invalidate() { count++ }
            override fun onMapResumed() {}
        }
        val first = KMMapCallbackInterfaceToJs(callback)
        assertTrue(same(first, KMMapCallbackInterfaceToJs(callback)), "Repeated callback identity")
        KMDjinniWasm.call(first, "invalidate")
        assertEquals(1, count)
        assertTrue(same(first, KMMapCallbackInterfaceToJs(KMMapCallbackInterfaceFromJs(first))), "Wrapped native identity")
        val native = cameraNative()
        KMMapInterfaceFromJs(native).setCallbackHandler(null)
        assertTrue(callbackIsUndefined(native), "Native optional must be undefined")
    }
    @Test fun factoriesUseTheInitializedModule() {
        KMDjinniWasm.initialize(moduleNative())
        val map = KMMapInterface.createWithOpenGl(KMMapConfigFromJs(mapConfigNative()), KMSchedulerInterfaceFromJs(KMDjinniWasm.obj()), 160f, true)
        assertTrue(map.is3d())
    }
    @Test fun bigIntegersAndByteBuffersPreserveTheirValues() {
        val record = KMLoggerData("wasm", listOf(Long.MIN_VALUE, Long.MAX_VALUE), 1, Long.MIN_VALUE, Long.MAX_VALUE, 9_007_199_254_740_993L, 0.5, 0.0, 0.0)
        val native = KMLoggerDataToJs(record)
        assertTrue(bigint(KMDjinniWasm.get(native, "numSamples")))
        val restored = KMLoggerDataFromJs(native)
        assertEquals(record.buckets, restored.buckets)
        assertEquals(record.numSamples, restored.numSamples)
        val data = byteArrayOf(0, 127, -128, -1).toKMDataRef()
        assertEquals(listOf(0.0, 127.0, 128.0, 255.0), KMDjinniWasm.array(KMDataRefToJs(data)).map { KMDjinniWasm.number(it) })
    }
    @Test fun promisesConvertRecordsInBothDirections(): Promise<JsAny?> {
        val promise = KMPromise<KMDataLoaderResult>()
        val native = KMFutureToJs(promise.future(), ::KMDataLoaderResultToJs)
        val restored = KMFutureFromJs(native, ::KMDataLoaderResultFromJs)
        promise.setDataLoaderResult(KMDataLoaderResult(null, "wasm-tag", KMLoaderStatus.OK, null, refresh = null))
        return restored.promise.then<JsAny?> {
            val value = restored.decode(it)
            assertEquals("wasm-tag", value.etag)
            assertEquals(KMLoaderStatus.OK, value.status)
            null
        }
    }
}
