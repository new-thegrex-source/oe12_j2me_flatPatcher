import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;

/** Draws textured horizontal planes into the retail renderer's background. */
public final class OeTexturedFlats {
    private static final int GRID_SIDE = 32;
    private static final int LEVEL_BYTES = GRID_SIDE * GRID_SIDE * 2;
    private static final int WORLD_LIMIT = GRID_SIDE * 64;
    private static final int MAX_DISTANCE = 2048;
    private static final int TEXTURE_MAGIC = 0x4f454631; // OEF1

    private static boolean opened;
    private static short[][] textures;
    private static byte[][] levels;
    private static int side;
    private static int texelShift;

    private OeTexturedFlats() {
    }

    private static void open() {
        opened = true;
        InputStream resource = new OeTexturedFlats().getClass().getResourceAsStream("/oe-flats.bin");
        if (resource == null) return;
        DataInputStream input = new DataInputStream(resource);
        try {
            if (input.readInt() != TEXTURE_MAGIC) return;
            int size = input.readUnsignedByte();
            int textureCount = input.readUnsignedByte();
            int levelCount = input.readUnsignedByte();
            int reserved = input.readUnsignedByte();
            if ((size != 32 && size != 64) || textureCount < 1 || textureCount > 64 ||
                    levelCount < 1 || levelCount > 14 || reserved != 0) return;

            short[][] images = new short[256][];
            for (int i = 0; i < textureCount; i++) {
                int id = input.readUnsignedByte();
                if (images[id] != null) return;
                short[] image = new short[size * size];
                for (int p = 0; p < image.length; p++) {
                    int low = input.readUnsignedByte();
                    image[p] = (short)(low | input.readUnsignedByte() << 8);
                }
                images[id] = image;
            }

            byte[][] maps = new byte[levelCount][LEVEL_BYTES];
            for (int i = 0; i < levelCount; i++) {
                input.readFully(maps[i]);
                for (int tile = 0; tile < LEVEL_BYTES; tile++) {
                    if (images[maps[i][tile] & 255] == null) return;
                }
            }
            if (input.read() != -1) return;
            side = size;
            texelShift = size == 32 ? 1 : 0;
            textures = images;
            levels = maps;
        } catch (IOException unused) {
            // The original renderer has already drawn the fallback colors.
        } finally {
            try {
                input.close();
            } catch (IOException unused) {
            }
        }
    }

    private static int rgb565(int color) {
        int red = color >>> 11;
        int green = (color >>> 5) & 63;
        int blue = color & 31;
        return ((red << 3 | red >>> 2) << 16) |
               ((green << 2 | green >>> 4) << 8) | (blue << 3 | blue >>> 2);
    }

    private static int blend(int color, int background, int weight) {
        int inverse = 256 - weight;
        int redBlue = ((color & 0xff00ff) * weight + (background & 0xff00ff) * inverse) >>> 8;
        int green = ((color & 0xff00) * weight + (background & 0xff00) * inverse) >>> 8;
        return 0xff000000 | (redBlue & 0xff00ff) | (green & 0xff00);
    }

    public static void draw(int[] pixels, int width, int height, int[] clipMin, int[] clipMax,
            int cameraX, int cameraY, int eyeZ, int sin, int cos, int floorZ, int ceilingZ,
            int floorRgb, int ceilingRgb, int level) {
        if (!opened) open();
        // Runtime levels above four are one higher than their physical map number.
        if (level > 4) level--;
        if (levels == null || level < 1 || level > levels.length || pixels == null ||
                width < 1 || height < 1 || height > pixels.length / width) return;

        int left = clipMin == null ? 0 : Math.max(0, clipMin[0]);
        int right = clipMax == null ? width : Math.min(width, clipMax[0]);
        int top = clipMin == null ? 0 : Math.max(0, clipMin[1]);
        int bottom = clipMax == null ? height : Math.min(height, clipMax[1]);
        byte[] tiles = levels[level - 1];
        for (int y = top; y < bottom; y++) {
            // Intersect the view ray at this pixel row with the horizontal plane.
            int row = 2 * y + 1 - height;
            boolean ceiling = row < 0;
            int planeOffset = ceiling ? LEVEL_BYTES / 2 : 0;
            int eyeDistance = ceiling ? ceilingZ - eyeZ : eyeZ - floorZ;
            if (eyeDistance <= 0 || row == 0) continue;
            long projected = ((long)eyeDistance * width << 16) / Math.abs(row);
            if (projected >= ((long)MAX_DISTANCE << 16)) continue;
            int distance = (int)projected;
            int units = distance >> 16;

            // Coordinates and row increments are 16.16 fixed point, like the wall renderer.
            long divisor = (long)width << 15;
            int stepU = (int)((long)sin * distance / divisor);
            int stepV = (int)((long)cos * distance / divisor);
            int first = 2 * left + 1 - width;
            int u = (cameraX << 16) + (int)((long)cos * distance >> 16) + stepU * first / 2;
            int v = (cameraY << 16) - (int)((long)sin * distance >> 16) + stepV * first / 2;

            // Use the game's currently drawn color for distance fade and scripted flashes.
            int background = left < right ? pixels[y * width + left] : (ceiling ? ceilingRgb : floorRgb);
            int original = ceiling ? ceilingRgb : floorRgb;
            int weight = (background & 0xffffff) == (original & 0xffffff) ? 224 : 176;
            weight = weight * (MAX_DISTANCE - units) / MAX_DISTANCE;
            int end = y * width + right;
            for (int dest = y * width + left; dest < end; dest++, u += stepU, v += stepV) {
                int xWorld = u >> 16;
                int yWorld = v >> 16;
                if (xWorld < 0 || xWorld >= WORLD_LIMIT || yWorld < 0 || yWorld >= WORLD_LIMIT) continue;
                int tile = planeOffset + (yWorld >> 6) * GRID_SIDE + (xWorld >> 6);
                short[] texture = textures[tiles[tile] & 255];
                int sample = ((yWorld & 63) >> texelShift) * side + ((xWorld & 63) >> texelShift);
                pixels[dest] = blend(rgb565(texture[sample] & 65535), background, weight);
            }
        }
    }
}
