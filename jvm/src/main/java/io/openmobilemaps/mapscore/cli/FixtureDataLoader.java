package io.openmobilemaps.mapscore.cli;

import io.openmobilemaps.mapscore.map.loader.BaseDataLoader;
import io.openmobilemaps.mapscore.shared.map.loader.LoaderStatus;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.CompletableFuture;

final class FixtureDataLoader extends BaseDataLoader {
    private final Path root;

    FixtureDataLoader(Path root) {
        this.root = root.toAbsolutePath().normalize();
    }

    @NotNull
    @Override
    protected CompletableFuture<LoadResult> fetchData(
            @NotNull String url, @Nullable String etag) {
        Path path = pathFor(url);
        try {
            byte[] data = Files.readAllBytes(path);
            return CompletableFuture.completedFuture(
                    new LoadResult(
                            url,
                            new ByteArrayInputStream(data),
                            null,
                            LoaderStatus.OK,
                            null));
        } catch (IOException exception) {
            return CompletableFuture.completedFuture(
                    new LoadResult(url, null, null, LoaderStatus.ERROR_404, exception.getMessage()));
        }
    }

    private Path pathFor(String url) {
        if (!url.startsWith("fixture://")) {
            return root.resolve("__network_is_disabled__");
        }
        Path path = root.resolve(url.substring("fixture://".length())).normalize();
        return path.startsWith(root) ? path : root.resolve("__invalid_fixture_path__");
    }
}
