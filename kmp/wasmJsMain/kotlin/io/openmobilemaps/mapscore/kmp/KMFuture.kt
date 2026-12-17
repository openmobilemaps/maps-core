@file:OptIn(kotlin.js.ExperimentalWasmJsInterop::class)
package io.openmobilemaps.mapscore.kmp

import kotlin.js.*

actual class KMFuture<T>(internal val promise: Promise<JsAny?>, internal val decode: (JsAny?) -> T)
private class FutureValue<T>(val value: T)

actual class KMPromise<T> actual constructor() {
    private lateinit var resolve: (JsAny?) -> Unit
    private val promise = Promise<JsAny?> { resolve, _ -> this.resolve = resolve }
    actual fun setValue(value: T) { resolve(FutureValue(value).toJsReference()) }
    @Suppress("UNCHECKED_CAST")
    actual fun setDataLoaderResult(value: KMDataLoaderResult) { setValue(value as T) }
    @Suppress("UNCHECKED_CAST")
    actual fun setTextureLoaderResult(value: KMTextureLoaderResult) { setValue(value as T) }
    actual fun future(): KMFuture<T> = KMFuture(promise) {
        requireNotNull(it).unsafeCast<JsReference<FutureValue<T>>>().get().value
    }
}
fun <T> KMFutureToJs(value: KMFuture<T>, convert: (T) -> JsAny?): JsAny =
    value.promise.then<JsAny?> { convert(value.decode(it)) }
fun <T> KMFutureFromJs(value: JsAny?, convert: (JsAny?) -> T): KMFuture<T> =
    KMFuture(requireNotNull(value).unsafeCast<Promise<JsAny?>>(), convert)
