package io.openmobilemaps.mapscore.kmp

actual abstract class KMDataRef

private class JsDataRef(val bytes: dynamic) : KMDataRef()

actual fun ByteArray.toKMDataRef(): KMDataRef = JsDataRef(KMDjinniJs.bytes(this))

fun KMDataRefToJs(value: KMDataRef): dynamic = (value as JsDataRef).bytes
fun KMDataRefFromJs(value: dynamic): KMDataRef = JsDataRef(value)
