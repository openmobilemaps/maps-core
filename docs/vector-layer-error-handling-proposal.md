# Vector layer loading recovery

Style and TileJSON initialization use the existing loader, ErrorManager, readiness callbacks and forceReload() APIs. Loader and layer interfaces and factory signatures are unchanged.

- Successful local/provider creation stays synchronous. Failed creation retains the inputs in a live layer; only missing both style input and provider returns null.
- Network errors, timeouts and HTTP 408/429/5xx retry after 1, 2, 4, 8, 16 and then 32 seconds while attached. Invalid content and other failures wait for an explicit retry.
- Failed initialization reports ERROR readiness and preserves diagnostics and the failing resource URL in ErrorManager. Error listeners and newly attached managers receive future changes without replay on registration. Readiness listeners receive the current state; recovery clears the initialization error.
- forceReload() bypasses backoff. Removing a layer invalidates pending retries and in-flight results. Calls made before initialization are guarded.
- Setup exceptions retain the parsed style and constructed sources; forceReload() retries the unfinished setup. Already parsed local styles use the same initialization task and error reporting.
- Readiness queries and source cleanup release the style mutex before synchronous actor access. Tile callbacks defer readiness notifications to the next map update.
- Successful fallback styles remain displayed. Reconnection does not replace them with a remote style.

## Connectivity

The native Apple and Android monitors implement a read-only Djinni NetworkMonitorInterface: getIsConnected(), addListener(), removeListener(subscriptionId). State is unknown until observed. Registration and snapshot reads are thread-safe; callbacks are serialized per listener and may be asynchronous or coalesced.

Standard map views attach a shared monitor automatically. Each map observes false-to-true transitions and schedules forceReload() on its attached layers: failed initialization retries immediately, and initialized tiled layers retry failed tiles while retaining successful ones. Replacing/detaching a monitor or destroying the map invalidates queued reconnects.

Raw maps attach a monitor explicitly:

```swift
map.setNetworkMonitor(MCNetworkMonitor.shared)
```

```kotlin
map.setNetworkMonitor(NetworkMonitor.getShared(context))
```

Passing nil/null opts out. Custom layers can obtain the provider through map.getNetworkMonitor(); keep the provider and subscription ID until removal. Apple exposes a Combine publisher on the main queue; Android exposes an isConnected StateFlow and supports an owning CoroutineScope that cancels observation and subscriptions. Android requires ACCESS_NETWORK_STATE, declared in the library manifest.

Connectivity is a retry hint, not proof of server reachability. Requests and cached/local loading are never gated on it; timed retries still recover when events are missed or only the server recovers. Only successful loading clears errors. ErrorManager still identifies errors by URL, so separate layers sharing a URL also share that error entry.

## Validation

Shared-core tests cover parsing, retry classification/backoff, error reporting, lifecycle and reconnect recovery; loading/connectivity cases also run with ASan and UBSan. Native tests cover monitor subscriptions and cleanup, including actual NWPathMonitor observation and Djinni ownership on macOS. Android native/JNI and Android KMP builds are checked. Android device connectivity, WASM and iOS KMP builds have not been exercised.

Regression checks cover readiness/removal lock ordering and retrying sprite-provider exceptions with local/remote styles, both with and without sources.
