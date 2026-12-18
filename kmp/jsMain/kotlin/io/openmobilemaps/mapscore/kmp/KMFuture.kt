package io.openmobilemaps.mapscore.kmp

import kotlin.js.Promise

actual class KMFuture<T>(internal val promise: Promise<T>)

actual class KMPromise<T> actual constructor() {
    private lateinit var resolve: (T) -> Unit
    private val promise = Promise<T> { resolve, _ -> this.resolve = resolve }
    actual fun setValue(value: T) { resolve(value) }
    @Suppress("UNCHECKED_CAST")
    actual fun setDataLoaderResult(value: KMDataLoaderResult) { resolve(value as T) }
    @Suppress("UNCHECKED_CAST")
    actual fun setTextureLoaderResult(value: KMTextureLoaderResult) { resolve(value as T) }
    actual fun future(): KMFuture<T> = KMFuture(promise)
}

fun <T> KMFutureToJs(value: KMFuture<T>, convert: (T) -> dynamic): dynamic = value.promise.then<dynamic> { convert(it) }
fun <T> KMFutureFromJs(value: dynamic, convert: (dynamic) -> T): KMFuture<T> =
    KMFuture<T>((value as Promise<dynamic>).then<T> { convert(it) })
