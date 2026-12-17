package io.openmobilemaps.mapscore.kmp

/**
 * Prepares a local data provider for [KMTiled2dMapVectorLayerInterface.createExplicitly].
 *
 * On the web, the vector layer calls its provider from worker threads, while a provider
 * implemented in Kotlin can only run on the browser main thread. There, the provider is wrapped
 * so that calls are forwarded to the main thread through [scheduler]. Other platforms return it unchanged.
 */
expect fun KMTiled2dMapVectorLayerLocalDataProviderInterface.forMapThreads(
    scheduler: KMSchedulerInterface,
): KMTiled2dMapVectorLayerLocalDataProviderInterface
