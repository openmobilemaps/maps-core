package io.openmobilemaps.mapscore.cli;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

class RenderingConfigurationTest {
    @TempDir Path temporaryDirectory;

    @Test
    void parsesCameraAndState() throws IOException {
        Path scenario =
                write(
                        """
                        {
                          "width": 640, "height": 480,
                          "bounds": [7.9, 46.3, 8.1, 46.5],
                          "camera": { "cameraZoom": 1000, "bearing": 45 },
                          "globalState": { "enabled": true },
                          "featureState": [
                            { "identifier": "42", "properties": { "size": 1.5 } }
                          ]
                        }
                        """);

        RenderingConfiguration parsed = RenderingConfiguration.read(scenario);

        assertEquals(640, parsed.width());
        assertEquals(1000.0, parsed.camera().cameraZoom());
        assertEquals(45.0f, parsed.camera().bearing());
        assertEquals(1, parsed.globalState().size());
        assertEquals("42", parsed.featureState().getFirst().identifier());
    }

    @Test
    void rejectsUnsupportedStateObjects() throws IOException {
        Path scenario =
                write(
                        """
                        { "width": 1, "height": 1, "bounds": [0, 0, 1, 1],
                          "globalState": { "nested": { "value": true } } }
                        """);

        assertThrows(IllegalArgumentException.class, () -> RenderingConfiguration.read(scenario));
    }

    @Test
    void appliesDefaultsAndIgnoresOtherCorpusFields() throws IOException {
        var parsed = RenderingConfiguration.read(write("""
                {"width": 1, "height": 2, "style": "style.json"}
                """));
        assertEquals(72.0f, parsed.pixelsPerInch());
        assertEquals(30.0, parsed.timeoutSeconds());
        assertEquals(0.0f, parsed.boundsPaddingPc());
        assertEquals(new RenderingConfiguration.Camera(null, null, null, null, null), parsed.camera());
        assertEquals(0, parsed.globalState().size());
        assertEquals(0, parsed.featureState().size());
    }

    @Test
    void rejectsInvalidTypedConfiguration() throws IOException {
        for (String fields : new String[] {
                "\"width\": 1.5", "\"width\": \"1\"", "\"width\": null", "\"height\": 0",
                "\"pixelsPerInch\": 0", "\"pixelsPerInch\": 1e100", "\"timeout\": -1",
                "\"bounds\": [0, 1]", "\"boundsPaddingPc\": -1",
                "\"camera\": {\"cameraZoom\": 0}", "\"camera\": {\"bearing\": \"45\"}",
                "\"camera\": {\"center\": [0]}", "\"camera\": {\"pitch\": 30}",
                "\"is3d\": true, \"camera\": {\"pitch\": 90}",
                "\"featureState\": [{\"identifier\": 42}]",
                "\"globalState\": {\"value\": null}", "\"globalState\": {\"value\": [1, \"a\"]}"
        }) {
            Path path = write("{\"width\": 1, \"height\": 1," + fields + "}");
            assertThrows(IllegalArgumentException.class, () -> RenderingConfiguration.read(path), fields);
        }
        for (String json : new String[] {"{\"width\": 1}", "null", "[]"}) {
            assertThrows(IllegalArgumentException.class, () -> RenderingConfiguration.read(write(json)));
        }
    }

    private Path write(String json) throws IOException {
        Path path = temporaryDirectory.resolve("scenario.json");
        Files.writeString(path, json);
        return path;
    }
}
