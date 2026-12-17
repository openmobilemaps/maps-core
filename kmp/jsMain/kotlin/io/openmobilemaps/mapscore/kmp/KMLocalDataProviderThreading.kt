package io.openmobilemaps.mapscore.kmp

actual fun KMTiled2dMapVectorLayerLocalDataProviderInterface.forMapThreads(
    scheduler: KMSchedulerInterface,
): KMTiled2dMapVectorLayerLocalDataProviderInterface = KMTiled2dMapVectorLayerLocalDataProviderInterfaceFromJs(
    KMDjinniJs.requireModule()["WebLocalDataProvider"]["asLocalDataProviderInterface"](
        KMTiled2dMapVectorLayerLocalDataProviderInterfaceToJs(this),
        KMSchedulerInterfaceToJs(scheduler),
    )
)
