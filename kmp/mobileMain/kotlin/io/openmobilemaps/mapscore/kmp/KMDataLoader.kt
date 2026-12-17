package io.openmobilemaps.mapscore.kmp

import io.ktor.client.HttpClient
import io.ktor.client.network.sockets.ConnectTimeoutException
import io.ktor.client.network.sockets.SocketTimeoutException
import io.ktor.client.plugins.HttpRequestTimeoutException
import io.ktor.client.plugins.expectSuccess
import io.ktor.client.request.HttpRequestBuilder
import io.ktor.client.request.get
import io.ktor.client.request.header
import io.ktor.client.statement.HttpResponse
import io.ktor.client.statement.bodyAsBytes
import io.ktor.http.HttpHeaders
import io.ktor.http.HttpStatusCode
import kotlinx.coroutines.*
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock

/** Loader implementation in KMP using ktor. */
class KMDataLoader(
	private val client: HttpClient,
	private val cacheInfo: CacheInspectionInterface? = null,
) : KMLoaderInterface, AutoCloseable {
	private val scope = CoroutineScope(
		SupervisorJob() + Dispatchers.IO
	)

	fun interface CacheInspectionInterface {
		abstract fun hasCached(url: String): Boolean
	}

	/** Tracking of ongoing requests for cancellation */
	private val ongoingCallsMutex = Mutex()
	private val ongoingCalls: MutableMap<String, MutableList<Job>> = mutableMapOf()

	override fun loadTexture(
		url: String,
		etag: String?,
		generateMipmaps: Boolean,
		premultiplyAlpha: Boolean,
	): KMTextureLoaderResult {
		return loadSync(url, TextureResultTraits(generateMipmaps, premultiplyAlpha))
	}

	override fun loadData(url: String, etag: String?): KMDataLoaderResult {
		return loadSync(url, DataResultTraits)
	}

	override fun loadTextureAsync(
		url: String,
		etag: String?,
		generateMipmaps: Boolean,
		premultiplyAlpha: Boolean,
	): KMFuture<KMTextureLoaderResult> {
		return loadAsyncWithRefresh(url, TextureResultTraits(generateMipmaps, premultiplyAlpha))
	}

	override fun loadDataAsync(url: String, etag: String?): KMFuture<KMDataLoaderResult> {
		return loadAsyncWithRefresh(url, DataResultTraits)
	}

	private fun <T> loadSync(
		url: String,
		traits: ResultTraits<T>,
	): T {
		return try {
			runBlocking {
				val job = currentCoroutineContext().job
				try {
					addOngoingCall(url, job)
					loadWithRefresh(url, traits)
				} finally {
					withContext(NonCancellable) {
						removeOngoingCall(url, job)
					}
				}
			}
		} catch (_: CancellationException) {
			traits.cancelled()
		}
	}

	private fun <T> loadAsyncWithRefresh(
		url: String,
		traits: ResultTraits<T>,
	): KMFuture<T> {
		return loadAsync(url, traits) { loadWithRefresh(url, traits) }
	}

	private fun <T> loadAsync(
		url: String,
		traits: ResultTraits<T>,
		loadBlock: suspend () -> T
	): KMFuture<T> {
		val promise = KMPromise<T>()
		val job = scope.launch(start = CoroutineStart.LAZY) {
			try {
				val result = loadBlock()
				traits.setPromise(promise, result)
			} catch (e: CancellationException) {
				traits.setPromise(promise, traits.cancelled())
				throw e
			}
		}
		runBlocking { addOngoingCall(url, job) }
		job.invokeOnCompletion {
			runBlocking { removeOngoingCall(url, job) }
		}
		job.start()
		return promise.future()
	}

	@Throws(CancellationException::class)
	private suspend fun <T> loadWithRefresh(
		url: String,
		traits: ResultTraits<T>,
	): T {
		val requestBuilderBlock: HttpRequestBuilder.() -> Unit = {
			expectSuccess = false
			header(HttpHeaders.Accept, "*/*")
		}

		var hasCachedResponse = false
		var cachedIsFresh = false
		var cachedIsStaleButUsable = false
		var cachedEtag: String? = null

		val cachedResult = withCatch(traits) {
			val response = client.get(url) {
				requestBuilderBlock()
				header(
					HttpHeaders.CacheControl,
					"only-if-cached, max-stale=${10 * 365 * 24 * 3600}" // 10 years
				)
			}
			hasCachedResponse = (response.status != HttpStatusCode.GatewayTimeout)
			cachedEtag = response.headers[HttpHeaders.ETag]
			val ttl = cacheStatusTTL(response)
			cachedIsFresh = (ttl == null) || (ttl >= 0)
			val staleWhileRevalidate = cacheControlStaleWhileRevalidate(response)
			if (ttl != null && ttl < 0) {
				cachedIsStaleButUsable = (-ttl < (staleWhileRevalidate ?: 0))
			}
			loadResponse(traits, response)
		}

		if (hasCachedResponse && cachedIsFresh) {
			return cachedResult
		} else if (hasCachedResponse && cachedIsStaleButUsable && traits.getStatus(cachedResult) == KMLoaderStatus.OK) {
			// Return cached response and concurrently revalidate
			val networkFuture = loadAsync(url, traits) {
				withCatch(traits) {
					val response = client.get(url, block = requestBuilderBlock)
					if (response.status == HttpStatusCode.OK && cachedEtag != null && cachedEtag == response.headers[HttpHeaders.ETag]) {
						traits.ok(null, null)
					} else {
						loadResponse(traits, response)
					}
				}
			}
			return traits.withRefresh(cachedResult, networkFuture)
		} else {
			// Fallback to default (network-)request
			return withCatch(traits) {
				val response = client.get(url, block = requestBuilderBlock)
				loadResponse(traits, response)
			}
		}
	}

	private val cacheStatusTTLRegex = "ttl=([-0-9]+)".toRegex()
	private fun cacheStatusTTL(response: HttpResponse): Long? {
		return response.headers.getAll("Cache-Status")
			?.flatMap { it.split(";") }
			?.flatMap { cacheStatusTTLRegex.findAll(it) }
			?.mapNotNull { it.groupValues[1].toLongOrNull() }
			?.min()
	}

	private fun cacheControlStaleWhileRevalidate(response: HttpResponse): Long? {
		return response.headers[HttpHeaders.CacheControl]
			?.split(",")
			?.map { it.trim() }
			?.firstOrNull { it.startsWith("stale-while-revalidate") }
			?.split("=")
			?.getOrNull(1)
			?.toLongOrNull()
	}

	private suspend fun <T> loadResponse(traits: ResultTraits<T>, response: HttpResponse): T {
		return when (response.status) {
			HttpStatusCode.OK -> traits.ok(response.bodyAsBytes(), response.headers["ETag"])
			HttpStatusCode.NoContent -> traits.ok(null, response.headers["ETag"])
			HttpStatusCode.BadRequest -> traits.err(KMLoaderStatus.ERROR_400, "400", null)
			HttpStatusCode.NotFound -> traits.err(
				KMLoaderStatus.ERROR_404, "404", response.headers["ETag"]
			)

			else -> traits.err(KMLoaderStatus.ERROR_OTHER, response.status.value.toString(), null)
		}
	}

	@Throws(CancellationException::class)
	private suspend fun <T> withCatch(traits: ResultTraits<T>, block: suspend () -> T): T {
		return try {
			block()
		} catch (e: CancellationException) {
			throw e
		} catch (_: ConnectTimeoutException) {
			traits.err(KMLoaderStatus.ERROR_TIMEOUT, "connect timeout", null)
		} catch (_: SocketTimeoutException) {
			traits.err(KMLoaderStatus.ERROR_TIMEOUT, "socket timeout", null)
		} catch (_: HttpRequestTimeoutException) {
			traits.err(KMLoaderStatus.ERROR_TIMEOUT, "http request timeout", null)
		} catch (e: Exception) {
			traits.err(KMLoaderStatus.ERROR_NETWORK, e.toString(), null)
		}
	}

	// Helper "trait" object to have common interface for KMTextureLoaderResult and KMDataLoaderResult
	private interface ResultTraits<T> {
		fun ok(body: ByteArray?, etag: String?): T
		fun err(status: KMLoaderStatus, errorCode: String, etag: String?): T
		fun withRefresh(result: T, refresh: KMFuture<T>): T
		fun getStatus(result: T): KMLoaderStatus

		fun setPromise(promise: KMPromise<T>, v: T)

		fun cancelled() = err(KMLoaderStatus.ERROR_OTHER, "cancelled", null)
	}


	private class TextureResultTraits(
		val generateMipmaps: Boolean,
		val premultiplyAlpha: Boolean,
	) : ResultTraits<KMTextureLoaderResult> {
		override fun ok(body: ByteArray?, etag: String?): KMTextureLoaderResult {
			val texture = body?.let { decodeTextureHolder(it, generateMipmaps, premultiplyAlpha) }
			return if (body != null && texture == null) {
				KMTextureLoaderResult(null, null, KMLoaderStatus.ERROR_OTHER, "decoding", null)
			} else {
				KMTextureLoaderResult(texture, etag, KMLoaderStatus.OK, null, null)
			}
		}

		override fun err(status: KMLoaderStatus, errorCode: String, etag: String?) =
			KMTextureLoaderResult(null, etag, status, errorCode, null)

		override fun withRefresh(result: KMTextureLoaderResult, refresh: KMFuture<KMTextureLoaderResult>) =
			result.withRefresh(refresh)

		override fun getStatus(result: KMTextureLoaderResult) = result.status

		override fun setPromise(promise: KMPromise<KMTextureLoaderResult>, v: KMTextureLoaderResult) {
			promise.setTextureLoaderResult(v)
		}
	}

	private object DataResultTraits : ResultTraits<KMDataLoaderResult> {
		override fun ok(body: ByteArray?, etag: String?) =
			KMDataLoaderResult(body?.toKMDataRef(), etag, KMLoaderStatus.OK, null, null)

		override fun err(status: KMLoaderStatus, errorCode: String, etag: String?) =
			KMDataLoaderResult(null, etag, status, errorCode, null)

		override fun withRefresh(result: KMDataLoaderResult, refresh: KMFuture<KMDataLoaderResult>) =
			result.withRefresh(refresh)

		override fun getStatus(result: KMDataLoaderResult) = result.status

		override fun setPromise(promise: KMPromise<KMDataLoaderResult>, v: KMDataLoaderResult) {
			promise.setDataLoaderResult(v)
		}
	}

	companion object {
		private fun KMDataLoaderResult.withRefresh(refresh: KMFuture<KMDataLoaderResult>) =
			KMDataLoaderResult(
				data, etag, status, errorCode, object : KMDataLoaderResultFutureInterface {
					override fun get() = refresh
				})

		private fun KMTextureLoaderResult.withRefresh(refresh: KMFuture<KMTextureLoaderResult>) =
			KMTextureLoaderResult(
				data, etag, status, errorCode, object : KMTextureLoaderResultFutureInterface {
					override fun get() = refresh
				})
	}

	private suspend fun addOngoingCall(url: String, job: Job) {
		ongoingCallsMutex.withLock {
			ongoingCalls.getOrPut(url) { mutableListOf() }.add(job)
		}
	}

	private suspend fun removeOngoingCall(url: String, job: Job) {
		ongoingCallsMutex.withLock(owner = job) {
			var empty = false
			ongoingCalls[url]?.apply {
				remove(job)
				empty = isEmpty()
			}
			if (empty) {
				ongoingCalls.remove(url)
			}
		}
	}

	override fun hasCached(url: String): Boolean? {
		// Note: not checking cache status here with a request through the http client, not even as fallback,
		// as this is too slow and prone to blocking.
		return cacheInfo?.hasCached(url)
	}

	override fun cancel(url: String) {
		val jobsToCancel = runBlocking {
			ongoingCallsMutex.withLock {
				ongoingCalls.remove(url)?.toList()
			}
		}
		scope.launch {
			jobsToCancel?.onEach { it.cancel() }
		}
	}

	override fun close() {
		scope.cancel()
	}
}
