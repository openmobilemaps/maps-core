@file:OptIn(kotlin.js.ExperimentalWasmJsInterop::class)
package io.openmobilemaps.mapscore.kmp

import kotlin.js.JsAny

actual abstract class KMDataRef
private class WasmDataRef(val bytes: JsAny) : KMDataRef()
actual fun ByteArray.toKMDataRef(): KMDataRef = WasmDataRef(KMDjinniWasm.bytes(this))
fun KMDataRefToJs(value: KMDataRef): JsAny = (value as WasmDataRef).bytes
fun KMDataRefFromJs(value: JsAny?): KMDataRef = WasmDataRef(requireNotNull(value))
