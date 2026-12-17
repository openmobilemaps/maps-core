@file:OptIn(kotlin.js.ExperimentalWasmJsInterop::class)
package io.openmobilemaps.mapscore.kmp

import kotlin.js.JsAny

actual object KMMapInterfaceBridge {
    actual fun wrap(nativeHandle: Any): KMMapInterface = KMMapInterface(nativeHandle)
}

/** Bind resources returned by the existing web map controller. */
fun wrapWebMap(resources: JsAny): KMMapInterface {
    KMDjinniWasm.initialize(requireNotNull(KMDjinniWasm.get(resources, "mapsdk")))
    return KMMapInterfaceFromJs(KMDjinniWasm.get(resources, "map"))
}
