package io.openmobilemaps.mapscore.cli;

import io.openmobilemaps.mapscore.map.loader.FontLoader;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;

final class FileFontLoader extends FontLoader {
    private final Path fontDirectory;

    FileFontLoader(double dpi, Path fontDirectory) {
        super(dpi, FileFontLoader.class.getClassLoader(), "", "Roboto-Regular");
        this.fontDirectory = fontDirectory;
    }

    @Override
    protected FontDataStreams findFontData(String fontName) {
        try {
            InputStream image = Files.newInputStream(fontDirectory.resolve(fontName + ".png"));
            InputStream manifest = Files.newInputStream(fontDirectory.resolve(fontName + ".json"));
            return new FontDataStreams(image, manifest);
        } catch (IOException exception) {
            return null;
        }
    }
}
