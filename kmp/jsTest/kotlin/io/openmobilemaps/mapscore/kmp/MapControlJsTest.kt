package io.openmobilemaps.mapscore.kmp

import kotlin.js.Promise
import kotlin.test.*

class MapControlJsTest {
    @Test
    fun sharedMapControlsCallTheWebMapWithPlainJsRecords() {
        val native = js("({ zoom: 1, getCamera: function() { return this; }, setZoom: function(z, animated) { this.zoom = z; this.animated = animated; }, getZoom: function() { return this.zoom; }, moveToCenterPosition: function(c) { this.center = c; }, setBackgroundColor: function(c) { this.color = c; } })")
        val resources = js("({})")
        resources.map = native
        resources.mapsdk = js("({})")
        val map = wrapWebMap(resources)
        map.getCamera().setZoom(1234.5, true)
        assertEquals(1234.5, map.getCamera().getZoom())
        assertEquals(true, native.animated as Boolean)
        map.getCamera().moveToCenterPosition(KMCoord(4326, 8.55, 47.37, 0.0), false)
        assertEquals(4326, native.center.systemIdentifier as Int)
        assertEquals(8.55, native.center.x as Double)
        map.setBackgroundColor(KMColor(1f, 0.5f, 0f, 1f))
        assertEquals(0.5, native.color.g as Double)
    }

    @Test
    fun callbacksKeepIdentityAndUseUnmangledMethodNames() {
        var invalidations = 0
        val callback = object : KMMapCallbackInterface {
            override fun invalidate() { invalidations++ }
            override fun onMapResumed() {}
        }
        val native = js("({ setCallbackHandler: function(c) { this.callback = c; } })")
        val map = KMMapInterface(native as Any)
        map.setCallbackHandler(callback)
        val first = native.callback
        native.callback.invalidate()
        map.setCallbackHandler(callback)
        assertTrue(first === native.callback)
        assertEquals(1, invalidations)
        val wrapped = KMMapCallbackInterfaceFromJs(first)
        assertTrue(first === KMMapCallbackInterfaceToJs(wrapped))
        map.setCallbackHandler(null)
        assertTrue(js("native.callback === undefined") as Boolean)
    }

    @Test
    fun layersKeepTheirNativeHandles() {
        val native = js("({ layers: [], addLayer: function(l) { this.layers.push(l); }, getLayers: function() { return this.layers; }, removeLayer: function(l) { this.layers = this.layers.filter(function(x) { return x !== l; }); } })")
        val layerNative = js("({})")
        val layer = KMLayerInterfaceFromJs(layerNative)
        val map = KMMapInterface(native as Any)
        map.addLayer(layer)
        assertEquals(1, map.getLayers().size)
        assertTrue(KMLayerInterfaceToJs(map.getLayers().single()) === layerNative)
        map.removeLayer(layer)
        assertTrue(map.getLayers().isEmpty())
    }

    @Test
    fun staticFactoriesUseTheRegisteredModule() {
        val module = js("({ MapInterface: { createWithOpenGl: function(config, scheduler, density, is3d) { return { getMapConfig: function() { return config; }, is3d: function() { return is3d; } }; } } })")
        KMDjinniJs.initialize(module)
        val configNative = js("({ mapCoordinateSystem: { identifier: 4326, unitToScreenMeterFactor: 1, bounds: { topLeft: { systemIdentifier: 4326, x: -180, y: 90, z: 0 }, bottomRight: { systemIdentifier: 4326, x: 180, y: -90, z: 0 } } } })")
        val map = KMMapInterface.createWithOpenGl(KMMapConfigFromJs(configNative), KMSchedulerInterfaceFromJs(js("({})")), 160f, true)
        assertTrue(map.is3d())
    }

    @Test
    fun longsRoundTripThroughBigIntWithoutPrecisionLoss() {
        val record = KMLoggerData("test", listOf(Long.MIN_VALUE, Long.MAX_VALUE), 1, Long.MIN_VALUE, Long.MAX_VALUE, 9_007_199_254_740_993L, 1.0, 0.0, 0.0)
        val native = KMLoggerDataToJs(record)
        assertEquals("bigint", js("typeof native.numSamples") as String)
        val restored = KMLoggerDataFromJs(native)
        assertEquals(record.buckets, restored.buckets)
        assertEquals(record.start, restored.start)
        assertEquals(record.end, restored.end)
        assertEquals(record.numSamples, restored.numSamples)
    }

    @Test
    fun mapRecordsUseJavascriptMapAndNestedRecords() {
        val page = KMRectanglePackerPage(hashMapOf("icon" to KMRectI(1, 2, 3, 4)))
        val native = KMRectanglePackerPageToJs(page)
        assertTrue(js("native.uvs instanceof Map") as Boolean)
        assertEquals(1, native.uvs.get("icon").x as Int)
        assertEquals(3, KMRectanglePackerPageFromJs(native).uvs.getValue("icon").width)
    }

    @Test
    fun byteDataAndOptionalRecordsRoundTrip() {
        val bytes = byteArrayOf(0, 127, -128, -1)
        val record = KMDataLoaderResult(bytes.toKMDataRef(), null, KMLoaderStatus.OK, null, refresh = null)
        val native = KMDataLoaderResultToJs(record)
        assertTrue(js("native.data instanceof Uint8Array") as Boolean)
        assertEquals(255, native.data[3] as Int)
        assertTrue(js("native.etag === undefined") as Boolean)
        val restored = KMDataLoaderResultFromJs(native)
        assertEquals(KMLoaderStatus.OK, restored.status)
        assertNull(restored.etag)
        assertEquals(128, KMDataRefToJs(restored.data!!)[2] as Int)
    }

    @Test
    fun promisesConvertResolvedRecordsInBothDirections(): Promise<Unit> {
        val promise = KMPromise<KMDataLoaderResult>()
        val jsPromise = KMFutureToJs(promise.future(), ::KMDataLoaderResultToJs)
        val roundTrip = KMFutureFromJs(jsPromise, ::KMDataLoaderResultFromJs)
        promise.setDataLoaderResult(KMDataLoaderResult(null, "tag", KMLoaderStatus.OK, null, refresh = null))
        return roundTrip.promise.then<Unit> { result ->
            assertEquals("tag", result.etag)
            assertEquals(KMLoaderStatus.OK, result.status)
        }
    }
}
