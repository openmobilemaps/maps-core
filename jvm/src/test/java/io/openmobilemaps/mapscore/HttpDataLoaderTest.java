package io.openmobilemaps.mapscore;

import static org.junit.jupiter.api.Assertions.*;

import io.openmobilemaps.mapscore.map.loader.BaseDataLoader;
import io.openmobilemaps.mapscore.map.loader.HttpDataLoader;
import io.openmobilemaps.mapscore.shared.map.loader.LoaderStatus;

import org.junit.jupiter.api.Test;

import javax.imageio.ImageIO;
import java.awt.image.BufferedImage;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutionException;

public class HttpDataLoaderTest {
    @Test
    public void concurrentRawAndColorRequestsPreserveTheirOwnAlphaMode() throws Exception {
        var image = new BufferedImage(2, 1, BufferedImage.TYPE_INT_ARGB);
        image.setRGB(0, 0, 0x80ff4000);
        image.setRGB(1, 0, 0x00ff0000);
        var png = new ByteArrayOutputStream();
        assertTrue(ImageIO.write(image, "png", png));
        var ready = new CompletableFuture<Void>();
        var loader = new BaseDataLoader() {
            @Override
            protected CompletableFuture<LoadResult> fetchData(String url, String etag) {
                return ready.thenApply(ignored -> new LoadResult(
                        url, new ByteArrayInputStream(png.toByteArray()), null, LoaderStatus.OK, null));
            }
        };
        var raw = loader.loadTextureAsync("tile.png", null, false, false);
        var color = loader.loadTextureAsync("tile.png", null, false, true);
        ready.complete(null);
        assertArrayEquals(new byte[] {-1, 64, 0, -128, -1, 0, 0, 0}, raw.get().getData().getTextureRgbaBytes().array());
        assertArrayEquals(new byte[] {-128, 32, 0, -128, 0, 0, 0, 0}, color.get().getData().getTextureRgbaBytes().array());
    }

    @Test
    public void webPImageReaderAvailable() {
        assertTrue(ImageIO.getImageReadersByFormatName("WebP").hasNext());
    }

    @Test
    public void loadDataOk() {
        var loader = new HttpDataLoader();
        var result =
                loader.loadData(
                        "https://openmobilemaps.io/images/openmobilemaps-logo-combined.svg", null);
        assertNotNull(result);
        assertEquals(result.getStatus(), LoaderStatus.OK);
        assertNotNull(result.getEtag());
        assertFalse(result.getEtag().isBlank());
        var data = result.getData();
        assertNotNull(data);
        assertTrue(data.isDirect(), "data buffer must be direct allocated");
        final var expectedPrefix = "<svg ";
        data.rewind();
        var buf = new byte[expectedPrefix.getBytes().length];
        data.get(buf);
        assertEquals(new String(buf), expectedPrefix);
    }

    @Test
    public void loadDataFail404() {
        var loader = new HttpDataLoader();
        var result =
                loader.loadData("https://openmobilemaps.io/this-file-does-not-exist.svg", null);
        assertNotNull(result);
        assertEquals(result.getStatus(), LoaderStatus.ERROR_404);
    }

    @Test
    public void loadTextureOk() {
        var loader = new HttpDataLoader();
        var result = loader.loadTexture("https://openmobilemaps.io/images/favicon.png", null, false, true);
        assertNotNull(result);
        assertEquals(result.getStatus(), LoaderStatus.OK);
        assertNotNull(result.getEtag());
        assertFalse(result.getEtag().isBlank());
        var data = result.getData();
        assertNotNull(data);
        assertEquals(data.getImageHeight(), 32);
        assertEquals(data.getImageWidth(), 32);
    }

    @Test
    public void loadTextureFailDecode() {
        var loader = new HttpDataLoader();
        // cannot load HTML document as an image...
        var result = loader.loadTexture("https://openmobilemaps.io/", null, false, true);
        assertNotNull(result);
        assertEquals(result.getStatus(), LoaderStatus.ERROR_OTHER);
    }

    @Test
    public void loadImageConcurrent() throws ExecutionException, InterruptedException {
        var imgUrl = "https://openmobilemaps.io/images/favicon.png";
        var loader = new HttpDataLoader();
        var futureA = loader.loadTextureAsync(imgUrl, null, false, true);
        var futureB = loader.loadTextureAsync(imgUrl, null, false, true);

        // concurrent load returns same result:
        var resultA = futureA.get();
        var resultB = futureB.get();
        assertEquals(resultA.getStatus(), LoaderStatus.OK);
        assertEquals(resultB.getStatus(), LoaderStatus.OK);
        assertSame(resultA.getData(), resultB.getData());

        // later load returns a new object:
        var futureC = loader.loadTextureAsync(imgUrl, null, false, true);
        var resultC = futureC.get();
        assertEquals(resultC.getStatus(), LoaderStatus.OK);
        assertNotSame(resultC.getData(), resultB.getData());
    }
}
