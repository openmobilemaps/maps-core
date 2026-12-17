package io.openmobilemaps.mapscore;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.fail;

import java.awt.image.BufferedImage;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.TimeUnit;
import java.nio.file.Paths;

import javax.imageio.ImageIO;

final class GoldenImageAssertions {
    private static final boolean updateGolden =
            Boolean.parseBoolean(System.getProperty("updateGolden", "false"));

    private GoldenImageAssertions() {}

    static String loadResource(Class<?> testClass, String resourceName) {
        try {
            try (InputStream resource = testClass.getResourceAsStream("/" + resourceName)) {
                if (resource == null) {
                    fail("Resource not found: " + resourceName);
                }
                return new String(resource.readAllBytes());
            }
        } catch (IOException e) {
            return fail("Failed to load resource", e);
        }
    }

    static BufferedImage loadImageResource(Class<?> testClass, String resourceName) {
        try {
            try (InputStream resource = testClass.getResourceAsStream("/" + resourceName)) {
                if (resource == null) {
                    fail("Resource not found: " + resourceName);
                }
                return ImageIO.read(resource);
            }
        } catch (IOException e) {
            return fail("Failed to load image resource", e);
        }
    }

    static void assertImageMatchesReference(
            Class<?> testClass, BufferedImage expected, BufferedImage actual, String name) {
        assertImageMatchesReference(testClass, expected, actual, name, null);
    }

    static void assertImageMatchesReference(
            Class<?> testClass,
            BufferedImage expected,
            BufferedImage actual,
            String name,
            String message) {
        final var actualFile = dumpTestImage(testClass, actual, name, "actual");

        assertEquals(expected.getHeight(), actual.getHeight());
        assertEquals(expected.getWidth(), actual.getWidth());
        final var expectedFile = dumpTestImage(testClass, expected, name, "expected");
        final var diffFile = dumpTestImage(testClass, createDiffImage(expected, actual), name, "diff");
        // Compare exported PNGs, matching the corpus and avoiding in-memory/PNG rounding differences.
        try {
            BufferedImage expectedPng = ImageIO.read(expectedFile);
            BufferedImage actualPng = ImageIO.read(actualFile);
            String difference = perceptualDifference(expectedPng, actualPng);
            if (difference != null) {
                fail("RGB idiff -p comparison failed:\n" + difference
                        + "\nCheck artifacts: " + expectedFile + ", " + actualFile + ", " + diffFile
                        + (message == null ? "" : "\n" + message));
            }
        } catch (IOException e) {
            fail("Image comparison failed; requires `idiff`", e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            fail("Image comparison interrupted", e);
        }
    }

    private static String perceptualDifference(BufferedImage expected, BufferedImage actual)
            throws IOException, InterruptedException {
        Path directory = Files.createTempDirectory("omm-java-idiff-");
        Path expectedPath = directory.resolve("expected.png");
        Path actualPath = directory.resolve("actual.png");
        Path log = directory.resolve("idiff.log");
        try {
            ImageIO.write(rgbImage(expected), "png", expectedPath.toFile());
            ImageIO.write(rgbImage(actual), "png", actualPath.toFile());
            Process process = new ProcessBuilder("idiff", "-p", "-failpercent", "0",
                    expectedPath.toString(), actualPath.toString())
                    .redirectErrorStream(true).redirectOutput(log.toFile()).start();
            try {
                if (!process.waitFor(60, TimeUnit.SECONDS)) {
                    throw new IOException("idiff timed out after 60 seconds");
                }
                if (process.exitValue() == 0) return null;
                String output = Files.readString(log);
                if (process.exitValue() != 1 && process.exitValue() != 2) {
                    throw new IOException("idiff tool error (exit " + process.exitValue() + "): " + output);
                }
                return output;
            } finally {
                process.destroyForcibly();
            }
        } finally {
            Files.deleteIfExists(expectedPath);
            Files.deleteIfExists(actualPath);
            Files.deleteIfExists(log);
            Files.deleteIfExists(directory);
        }
    }

    private static BufferedImage rgbImage(BufferedImage image) {
        BufferedImage result = new BufferedImage(image.getWidth(), image.getHeight(), BufferedImage.TYPE_INT_RGB);
        int[] pixels = image.getRGB(0, 0, image.getWidth(), image.getHeight(), null, 0, image.getWidth());
        result.setRGB(0, 0, image.getWidth(), image.getHeight(), pixels, 0, image.getWidth());
        return result;
    }

    static void assertImageMatchesGolden(Class<?> testClass, BufferedImage actual, String name) {
        final String fileName = testClass.getSimpleName() + "_" + name + ".png";

        if (updateGolden) {
            try {
                Path goldenResource = Paths.get("src", "test", "resources", "golden", fileName);
                goldenResource.getParent().toFile().mkdirs();
                ImageIO.write(rgbImage(actual), "png", goldenResource.toFile());
                System.out.println("Updated golden image: " + goldenResource.toAbsolutePath());
            } catch (IOException e) {
                System.err.println("Failed to update golden image: " + e.getMessage());
            }
            return;
        }

        String goldenImgResource = "/golden/" + fileName;
        InputStream goldenImgStream = testClass.getResourceAsStream(goldenImgResource);
        if (goldenImgStream == null) {
            dumpTestImage(testClass, actual, name, "actual");
            fail("required resource " + goldenImgResource + " not found.");
        }
        BufferedImage golden = null;
        try {
            golden = ImageIO.read(goldenImgStream);
        } catch (IOException e) {
            dumpTestImage(testClass, actual, name, "actual");
            fail("Could not get ground truth image: " + e.getMessage());
        }

        assertImageMatchesReference(
                testClass, golden, actual, name, "To approve changes, run: mvn test -DupdateGolden=true");
    }

    static File dumpTestImage(
            Class<?> testClass, BufferedImage image, String name, String state) {
        final String fileName = testClass.getSimpleName() + "_" + name + "_" + state + ".png";

        File diffDir = new File("test-diffs");
        diffDir.mkdirs();

        File file = new File(diffDir, fileName);
        try {
            ImageIO.write(image, "png", file);
            System.out.println("Wrote " + state + " image to: " + file.getAbsolutePath());
        } catch (IOException e) {
            System.err.println("Failed to write image: " + e.getMessage());
        }
        return file;
    }

    private static BufferedImage createDiffImage(BufferedImage golden, BufferedImage actual) {
        int w = golden.getWidth();
        int h = golden.getHeight();
        BufferedImage diff = new BufferedImage(w, h, BufferedImage.TYPE_INT_RGB);

        for (int x = 0; x < w; x++) {
            for (int y = 0; y < h; y++) {
                int goldenRGB = golden.getRGB(x, y);
                int actualRGB = actual.getRGB(x, y);

                if ((goldenRGB & 0x00FFFFFF) == (actualRGB & 0x00FFFFFF)) {
                    int gray = (goldenRGB >> 16) & 0xFF;
                    gray = gray / 3;
                    diff.setRGB(x, y, (gray << 16) | (gray << 8) | gray);
                } else {
                    diff.setRGB(x, y, 0xFF0000);
                }
            }
        }
        return diff;
    }
}
