// cc -lSDL2 this.c ; ./a.out media/sprite.bmp media/tileset.bmp media/tilemap.bin 256
#if tcc
#define SDL_MAIN_HANDLED
#define SDL_DISABLE_IMMINTRIN_H
#endif
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>
#define MAX(A, B) (A > B ? A : B)
#define MIN(A, B) (A < B ? A : B)
#define u8str(u) hex(u >> 4), hex(u)
#define u16str(u) u8str(u >> 8), u8str(u)

// tile types, sorted like the tileset: the .ini gives the last tile index of each one
enum { OUTSIDE = -1, WALKABLE, COLISION, SWIMMING, PADDLING, SLOSHING, SOLID_SE, SOLID_SW, SOLID_NE, SOLID_NW, SLIPPERY, TELEPORT, BRIDGE_H, BRIDGE_V, STAIR_RU, STAIR_RD, TILE_TYPES };
char* tile_types[TILE_TYPES] = { "WALKABLE=", "COLISION=", "SWIMMING=", "PADDLING=", "SLOSHING=", "SOLID_SE=", "SOLID_SW=", "SOLID_NE=", "SOLID_NW=", "SLIPPERY=", "TELEPORT=", "BRIDGE_H=", "BRIDGE_V=", "STAIR_RU=", "STAIR_RD=" };
#define IS_DIAGONAL(T) (T >= SOLID_SE && T <= SOLID_NW)
#define IS_BRIDGE(T) (T == BRIDGE_H || T == BRIDGE_V)
#define IS_STAIR(T) (T == STAIR_RU || T == STAIR_RD)

struct {
    SDL_Renderer* render;
    SDL_Window* window;
    uint32_t width, height;
    int32_t x, y; // cam position on the world map
    uint32_t elevation; // player elevation the cam is aligned with
    uint32_t shift; // cam latency (log2) when following player
    SDL_Texture* font;
} view;
struct {
    uint8_t* map[2];
    uint32_t cols, rows, total;
    uint8_t last[TILE_TYPES];
} tilemap;
struct {
    SDL_Texture* texture[2];
    int size;
} tileset;
struct {
    SDL_Texture* texture[2];
    uint32_t col, row, width, height;
    uint32_t x, y;
//    uint8_t* map_cache;
} layers;
struct {
    SDL_Texture* texture;
    uint32_t dir, step, speed;
    int32_t size, x, y, old_x, old_y; // in pixel
    unsigned elevation; // in pixel, changed by the stairs
    _Bool debug, dead, god, sliding, on_bridge_from_side;
} player;
uint32_t last_view_x = ~0, last_view_y = ~0; // camera position of the last layers redraw (~0 to force one)

char hex(uint8_t u)
{
    u &= 0xf;
    return (u >= 0 && u <= 9) ? '0' + u : 'A' + u - 10;
}
uint8_t getTileAt(uint32_t x, uint32_t y) {
    int32_t tile_x = x / tileset.size; // (player.x + (player.size / 2))
    int32_t tile_y = y / tileset.size; // (player.y + player.size - 4)
    return tilemap.map[0][tile_x + (tile_y * tilemap.cols)];
}
int getTypeAt(int32_t x, int32_t y)
{
    if (x < 0 || y < 0 || x / tileset.size >= (int32_t)tilemap.cols || y / tileset.size >= (int32_t)tilemap.rows)
        return OUTSIDE;
    for (int type = 0; type < TILE_TYPES; type++)
        if (getTileAt(x, y) <= tilemap.last[type])
            return type;
    return COLISION;
}
_Bool isSolid(int32_t x, int32_t y)
{
    int type = getTypeAt(x, y);
    int32_t tile_x = x % tileset.size;
    int32_t tile_y = y % tileset.size;
    if (type == OUTSIDE || player.god)
        return type == OUTSIDE;
    switch (type) {
    case COLISION: return 1;
    case SOLID_SE: return tile_x > tileset.size - tile_y;
    case SOLID_SW: return tile_x < tile_y;
    case SOLID_NE: return tile_x > tile_y;
    case SOLID_NW: return tile_x < tileset.size - tile_y;
    }
    return 0;
}
// a bridge is entered along (walk over it) or across (walk below it), and shall be left the same way
_Bool isBridgeBlocked(int from, int to, _Bool aside)
{
    if (IS_BRIDGE(from) == IS_BRIDGE(to))
        return 0;
    int bridge = IS_BRIDGE(to) ? to : from;
    int ground = IS_BRIDGE(to) ? from : to;
    _Bool from_side = IS_BRIDGE(to) ? aside : player.on_bridge_from_side;
    _Bool below = from_side != (bridge == BRIDGE_H);
    return from_side != aside || (below && IS_DIAGONAL(ground)); // diagonal tiles are the corners of the bridge
}
void movePlayer(int32_t dx, int32_t dy)
{
    if (dx && dy) { // diagonal: one axis at a time, to follow the walls instead of being stuck
        movePlayer(dx, 0);
        if (player.sliding && player.x != player.old_x)
            return; // only allow 1 slide direction
        player.old_x = player.x;
        player.old_y = player.y;
        dx = 0;
    }
    player.sliding = 0;
    int32_t slide_x = player.x - player.old_x;
    int32_t slide_y = player.y - player.old_y;
    int32_t old_x = player.old_x = player.x;
    int32_t old_y = player.old_y = player.y;
    int32_t x = old_x + dx;
    int32_t y = old_y + dy;
    int old_type = getTypeAt(old_x, old_y);
    int type = getTypeAt(x, y);
    if (type == OUTSIDE)
        return;
    if (!player.god && abs(dx) > 1 && (IS_STAIR(type) || IS_STAIR(old_type))) { // pixel by pixel, to get on and off at the exact same place
        for (int32_t i = abs(dx) / 2; i; i--) // half speed, like water
            movePlayer(dx > 0 ? 1 : -1, 0);
        player.old_x = old_x;
        player.old_y = old_y;
        return;
    }
    int32_t climb = 0;
    if (!player.god) { // the targeted tile can alter the move...
        switch (type) {
        case SWIMMING:
        case PADDLING:
        case SLOSHING:
        case STAIR_RU:
        case STAIR_RD:
            x = old_x + (dx / 2 ?: dx);
            y = old_y + (dy / 2 ?: dy);
            break;
        case SOLID_SE:
        case SOLID_NW:
            if (isSolid(x, y)) { // over the corner: slide along the diagonal
                x = old_x - dy;
                y = old_y - dx;
            }
            break;
        case SOLID_SW:
        case SOLID_NE:
            if (isSolid(x, y)) {
                x = old_x + dy;
                y = old_y + dx;
            }
            break;
        case SLIPPERY: // only allow 1 slide direction
            player.sliding = 1;
            x = old_x + (slide_x ?: dx);
            y = old_y + (x != old_x ? 0 : slide_y ?: dy);
            break;
        case TELEPORT:
            x = 0xD0;
            y = 0xA0;
            break;
        }
        int stair = dx > 0 ? type : old_type; // rightmost one, to have the same path in both ways
        climb = stair == STAIR_RU ? dx : stair == STAIR_RD ? -dx : 0;
        y -= climb;
    }
    // ...so check where we really end up
    int new_type = getTypeAt(x, y);
    _Bool aside = x != old_x; // not dx: corners and ice can change the direction
    if (isSolid(x, y))
        return;
    if (!player.god && (isBridgeBlocked(old_type, type, dx != 0) || (type != TELEPORT && isBridgeBlocked(old_type, new_type, aside))))
        return;
    if (!player.god && IS_STAIR(old_type) != IS_STAIR(new_type) && x / tileset.size == old_x / tileset.size)
        return; // get on and off the stairs by their sides only
    if (IS_BRIDGE(new_type) && !IS_BRIDGE(old_type))
        player.on_bridge_from_side = aside;
    player.x = x;
    player.y = y;
    player.elevation += climb;
}
// no SDL_LoadFile* on SDL<2.0.6
void* loadFile(char* path, size_t* size)
{
    FILE* m = fopen(path, "rb");
    if (!m)
        exit(fprintf(stderr, "%s: not found\n", path));
    struct stat sb;
    stat(path, &sb);
    char* content = calloc(1, sb.st_size + 1); // always end with a \0
    fread(content, sb.st_size, 1, m);
    if (size)
        *size = sb.st_size;
    fclose(m);
    return content;
}

char* getVal(char* conf, size_t conf_len, char* key)
{
    for (char* line = conf; line < conf + conf_len; line += strlen(line) + 1)
        if (!strncmp(line, key, strlen(key)))
            return line + strlen(key);
    return NULL;
}

_Bool HandleEvent()
{
    uint32_t map_w = tilemap.cols * tileset.size;
    uint32_t map_h = tilemap.rows * tileset.size;
    for (SDL_Event event; SDL_PollEvent(&event);) { // event loop
        player.dead |= event.type == SDL_QUIT; // closed from OS
        if (event.type != SDL_KEYDOWN || event.key.repeat)
            continue; // we only care about key press
        SDL_Scancode sc = event.key.keysym.scancode; // shorthand
        if (sc == SDL_SCANCODE_D) { // enable debug view on "D" press
            player.debug = !player.debug;
            last_view_x = ~0; // tiles indexes are drawn on the layers
        }
        player.dead |= sc == SDL_SCANCODE_ESCAPE; // quit on ESC
        if ((SDL_SCANCODE_RIGHT <= sc) && (sc <= SDL_SCANCODE_UP))
            player.dir = sc & 0x3; // SDL2 dependant, but simple enought
        if (sc == SDL_SCANCODE_G)
            player.god = !player.god;
        if (sc == SDL_SCANCODE_F)
            SDL_SetWindowFullscreen(view.window, (SDL_GetWindowFlags(view.window) & SDL_WINDOW_FULLSCREEN) ^ SDL_WINDOW_FULLSCREEN);
    }
    const uint8_t* held = SDL_GetKeyboardState(NULL);
    int32_t move_x = held[SDL_SCANCODE_RIGHT] - held[SDL_SCANCODE_LEFT];
    int32_t move_y = held[SDL_SCANCODE_DOWN] - held[SDL_SCANCODE_UP];
    if (!move_x != !move_y) // only one direction left: face it
        player.dir = (move_x ? (move_x > 0 ? SDL_SCANCODE_RIGHT : SDL_SCANCODE_LEFT) : (move_y > 0 ? SDL_SCANCODE_DOWN : SDL_SCANCODE_UP)) & 0x3;
    player.speed = SDL_GetModState() & KMOD_SHIFT ? 8 : 2; // px per frame
    movePlayer(move_x * player.speed, move_y * player.speed); // also continue sliding when nothing is held
    return move_x || move_y;
}

// void init(char* player_path, char* tileset_path, char* tilemap_path, uint32_t tilemap_cols, char* font_path)
void init(char* ini)
{
    SDL_Init(SDL_INIT_EVERYTHING);
    size_t conf_len;
    char* conf = loadFile(ini, &conf_len);
    for (size_t i = 0; i < conf_len; i++) // replace \n with string terminator
        if (conf[i] == '\n')
            conf[i] = '\0';
    view.width = atoi(getVal(conf, conf_len, "WINDOWW=") ?: "320");
    view.height = atoi(getVal(conf, conf_len, "WINDOWH=") ?: "240");
    view.shift = 3;
    view.window = SDL_CreateWindow("tilemap demo", 0, 0, view.width, view.height, 0);
    view.render = SDL_CreateRenderer(view.window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    view.font = SDL_CreateTextureFromSurface(view.render, SDL_LoadBMP(getVal(conf, conf_len, "DBGFONT=") ?: "font.bmp")); // convert -depth 8 -size 16x544 rgba:zelda.rgba rgba.png

    player.texture = SDL_CreateTextureFromSurface(view.render, SDL_LoadBMP(getVal(conf, conf_len, "SPRITES=") ?: "sprites.bmp"));
    SDL_QueryTexture(player.texture, NULL, NULL, &player.size, NULL);
    tileset.texture[0] = SDL_CreateTextureFromSurface(view.render, SDL_LoadBMP(getVal(conf, conf_len, "TILESET=")?:getVal(conf, conf_len, "TILESET0="))); // convert -depth 8 -size 16x544 rgba:zelda.rgba rgba.png
    SDL_QueryTexture(tileset.texture[0], NULL, NULL, &tileset.size, NULL); // use BMP width as sprite size reference
    if (!tileset.size)
        exit(fprintf(stderr, "%s: TILESET is missing or is not a BMP\n", ini));
    layers.width = (view.width / tileset.size + 2) * tileset.size; // +2: tiles partially visible on both sides
    layers.height = (view.height / tileset.size + 2) * tileset.size;
    layers.texture[0] = SDL_CreateTexture(view.render, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, layers.width, layers.height);
    // layers.map_cache = malloc((layers.width / tileset.size) * (layers.height / tileset.size) * sizeof(*tilemap.map));
    size_t tilemap_size;
    tilemap.map[0] = loadFile(getVal(conf, conf_len, "TILEMAP=")?:getVal(conf, conf_len, "TILEMAP0="), &tilemap_size);
    tilemap.cols = atoi(getVal(conf, conf_len, "MAPCOLS=") ?: "0");
    tilemap.rows = tilemap.cols ? tilemap_size / tilemap.cols : 0;
    if (!tilemap.rows)
        exit(fprintf(stderr, "%s: MAPCOLS is missing or larger than the tilemap\n", ini));
    tilemap.total = tilemap.rows * tilemap.cols;
    char* overlay = getVal(conf, conf_len, "TILEMAP1=");
    if (overlay) {
        tilemap.map[1] = loadFile(overlay, &tilemap_size);
        layers.texture[1] = SDL_CreateTexture(view.render, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, layers.width, layers.height);
        tileset.texture[1] = SDL_CreateTextureFromSurface(view.render, SDL_LoadBMP(getVal(conf, conf_len, "TILESET1=")));
        SDL_SetTextureBlendMode(tileset.texture[1], SDL_BLENDMODE_NONE); // copying tiles shall replace targeted ones
        SDL_SetTextureBlendMode(layers.texture[1], SDL_BLENDMODE_BLEND); // copying this layer shall blend the alpha
    }
    for (int type = 0; type < TILE_TYPES; type++)
        tilemap.last[type] = atoi(getVal(conf, conf_len, tile_types[type]) ?: type == WALKABLE ? "99" : "0");
    player.x = player.old_x = MIN(atoi(getVal(conf, conf_len, "SPAWN_X=")?:"0"), tilemap.cols * tileset.size - 1);
    player.y = player.old_y = MIN(atoi(getVal(conf, conf_len, "SPAWN_Y=")?:"0"), tilemap.rows * tileset.size - 1);
    player.elevation = view.elevation = atoi(getVal(conf, conf_len, "SPAWN_Z=")?:"0");
    player.on_bridge_from_side = getTypeAt(player.x, player.y) == BRIDGE_H; // spawn over the bridges
}

void fini()
{
    for(int i = 0; i < sizeof(layers.texture) / sizeof(*layers.texture); i++)
        SDL_DestroyTexture(layers.texture[i]);
    SDL_DestroyTexture(player.texture);
    SDL_DestroyRenderer(view.render);
    SDL_DestroyWindow(view.window);
    SDL_Quit();
}

void player_draw()
{
    SDL_RenderCopy(view.render, player.texture,
        &(SDL_Rect) { 0, (player.dir * 2 + player.step) * player.size, player.size, player.size },
        &(SDL_Rect) { player.x - view.x - (player.size/2), player.y - view.y - player.size, player.size, player.size });
    int type = getTypeAt(player.x, player.y);
    if (IS_BRIDGE(type) && player.on_bridge_from_side == (type == BRIDGE_H))
        return; // walking over the bridge
    // walking below: draw again the tiles hiding the player
    int32_t size = tileset.size;
    for (int32_t y = (player.y - player.size) / size; y <= (player.y - 1) / size; y++)
        for (int32_t x = (player.x - player.size / 2) / size; x <= (player.x + player.size / 2 - 1) / size; x++)
            if (getTypeAt(player.x, y * size) == BRIDGE_H || getTypeAt(x * size, player.y) == BRIDGE_V)
                SDL_RenderCopy(view.render, layers.texture[0],
                    &(SDL_Rect) { x * size % layers.width, y * size % layers.height, size, size },
                    &(SDL_Rect) { x * size - view.x, y * size - view.y, size, size });
}

void layer_render(uint8_t level)
{
    int w = layers.width, h = layers.height;
    for (int i = 0; i < 4; i++) // the layer wraps around: draw it 4 times, SDL clips what is off-screen
        SDL_RenderCopy(view.render, layers.texture[level], NULL,
            &(SDL_Rect) { (i & 1) * w - view.x % w, (i >> 1) * h - view.y % h, w, h });
}
uint32_t printXY(uint32_t x, uint32_t y, char* str)
{
    for (; *str; str++, x += 5) {
        char c = (*str > '_' ? *str - 32 : *str) % 64; // wrap ascii table to 64chars
        SDL_RenderCopy(view.render, view.font,
            &(SDL_Rect) { 0, c * 8, 6, 8 },
            &(SDL_Rect) { x, y, 6, 8 });
    }
    return x;
}

// TODO use layers.map_cache to avoid useless RenderCopy
int last;
void map_to_layers(uint32_t view_x, uint32_t view_y)
{
    // no update if we are on the same tile
    if (view_x / tileset.size == last_view_x / tileset.size
        && view_y / tileset.size == last_view_y / tileset.size)
        return;
    // no such layer to draw
    for (uint8_t level = 0; level < sizeof(layers.texture) / sizeof(*layers.texture); level++) {
        if(!tilemap.map[level] || !layers.texture[level] || !tileset.texture[level])
            break;
        SDL_SetRenderTarget(view.render, layers.texture[level]);
        for (uint32_t map_row = view_y / tileset.size, map_end = map_row + layers.height / tileset.size; map_row < map_end; map_row++) {
            for (uint32_t map_col = view_x / tileset.size, map_end = map_col + layers.width / tileset.size; map_col < map_end; map_col++) {
                uint32_t tile = map_col + (map_row * tilemap.cols);
                uint32_t layer_col = map_col % (layers.width / tileset.size);
                uint32_t layer_row = map_row % (layers.height / tileset.size);
                SDL_RenderCopy(view.render, tileset.texture[level],
                    &(SDL_Rect) { 0, tilemap.map[level][tile % tilemap.total] * tileset.size, tileset.size, tileset.size },
                    &(SDL_Rect) { layer_col * tileset.size, layer_row * tileset.size, tileset.size, tileset.size });
                if (player.debug)
                    printXY(layer_col * 16, layer_row * 16, (char[]) { u8str(tilemap.map[level][tile % tilemap.total]), 0 });
            }
        }
    }
    last = view_x / tileset.size + view_y / tileset.size;
    last_view_x = view_x;
    last_view_y = view_y;
}
void camera_follow()
{
    // don't follow the elevation changes (stairs), as long as the player stays around the center
    int32_t max_lift = view.height / 5;
    int32_t lift = player.elevation - view.elevation;
    lift = MIN(MAX(-max_lift, lift), max_lift);
    view.elevation = player.elevation - lift;
    int delta_x = player.x - (view.x + view.width / 2);
    int delta_y = player.y + lift - (view.y + view.height / 2);
    view.x += delta_x / (1 << view.shift); // update view.x,y now to avoid bike-shading effect when moving
    view.y += delta_y / (1 << view.shift); // TODO: look toward player direction
    view.y = MIN(MAX(player.y - (int32_t)view.height, view.y), player.y - player.size); // never lose the player
    view.x = MIN(MAX(0, view.x), tilemap.cols * tileset.size - view.width);
    view.y = MIN(MAX(0, view.y), tilemap.rows * tileset.size - view.height);
}

int main(int argc, char** argv)
{
    if (argc < 2) {
        return printf("USAGE:\n\t%s conf.ini\n", argv[0]);
    }
    init(argv[1]);
    for (uint32_t last_frame = SDL_GetTicks(); !player.dead; last_frame = SDL_GetTicks()) { // mainloop
        _Bool moved = HandleEvent(); // update player.x,y
        camera_follow();

        map_to_layers(view.x, view.y);

        SDL_SetRenderTarget(view.render, NULL);
        layer_render(0);
        player_draw();
        layer_render(1);


        printXY(6, 8, (char[]) { 'C', 'A', 'M', ':', u16str(view.x), ' ', u16str(view.y), 0 });
        printXY(6, 16, (char[]) { 'U', 'S', 'R', ':', u16str(player.x), ' ', u16str(player.y), ' ', u16str(player.elevation), 0 });
        printXY(6, 24, (char[]) { 'G', 'O', 'D', ':', player.god ? 'Y' : 'N', 0 });
        SDL_RenderCopy(view.render, tileset.texture[0],
            &(SDL_Rect) { 0, getTileAt(player.x,player.y) * tileset.size, tileset.size, tileset.size },
            &(SDL_Rect) { 6, 40, tileset.size, tileset.size });
        SDL_SetRenderDrawColor(view.render, 0xFF, 0x00, 0x00, 0xFF);
        SDL_RenderDrawPoint(view.render, 6 + player.x%tileset.size, 40 + player.y%tileset.size);
        SDL_RenderPresent(view.render);
        while (SDL_GetTicks() - last_frame < 1000 / 60) // moves are per frame: same speed on 144Hz or without vsync
            SDL_Delay(1);
    }
    fini();
}
/*
TILES flags:
- hoverlay
- slash stairs: y++ when x++; z++ when enter from Down or Left
- backslash stairs: y-- when x++; z++ when enter from Down or Left
- crossover:flag if from L or R, can walk any crossover, can ony exit from L/R if flag
- snow: walk using velocity
- water: walk using velocity
*/