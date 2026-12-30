/* The operation table: every operation a PLOB3D file can run, with its parameters. This is the
 * whole modeling vocabulary (spec/operations.md); anything else is an error at load time. */
#include "internal.h"
#include "ops.h"

#define POS P_POS
#define REQ P_REQ
#define PR (P_POS | P_REQ)

/* Parameter groups */
#define PLACE {"at", T_VEC3, 0, 0}, {"rotate", T_VEC3, 0, 0}, {"tag", T_STR, 0, 0}, {"material", T_STR, 0, 0}
#define ROUND PLACE, {"axis", T_AXIS, 0, 0}, {"spin", T_NUM, 0, 0}
#define COMBINE {"add", T_BOOL, 0, 0}, {"sub", T_BOOL, 0, 0}, {"and", T_BOOL, 0, 0}, {"expect", T_INT, 0, 0}, {"allowEmpty", T_BOOL, 0, 0}
#define FALLOFF {"falloff", T_NUM, 0, 0}, {"curve", T_ENUM, 0, "smooth|linear|sharp|root|sphere|constant"}
#define AXES {"x", T_NUM, 0, 0}, {"y", T_NUM, 0, 0}, {"z", T_NUM, 0, 0}
#define CAPS "ngon|fan|quads|grid|none"

static const opdef OPS[] = {
    /* ---------------------------------------------------------------- settings and meta */
    {"expect", op_expect, 0, "checks on the finished model", {{"closed", T_BOOL, 0, 0}, {"maxTris", T_INT, 0, 0}, {"apart", T_PAIRS, 0, 0}}},
    {"allow", op_allow, 0, "downgrade warning codes to info", {{"codes", T_STRS, PR, 0}}},
    {"seed", op_seed, 0, "seed for the random operations that follow", {{"value", T_INT, PR, 0}}},
    {"symmetry", op_symmetry, 0, "mirror editing on or off: transforms also move the mirror-image vertices",
        {{"axis", T_ENUM, PR, "x|y|z|none"}, {"at", T_NUM, 0, 0}}},
    {"marker", op_marker, 0, "a named point (attachment point, pivot)", {{"name", T_STR, PR, 0}, {"at", T_POINT_OR_CURSOR, REQ, 0}, {"dir", T_DIR, 0, 0},
        {"props", T_REC, 0, 0}}},
    {"object", op_object, 0, "switch to (or create) a named object", {{"name", T_STR, PR, 0}, {"from", T_STR, 0, 0}, {"export", T_BOOL, 0, 0},
        {"import", T_PATH, 0, 0}, {"at", T_VEC3, 0, 0}, {"rotate", T_VEC3, 0, 0}, {"scale", T_NUM_OR_VEC3, 0, 0}, {"prefix", T_STR, 0, 0},
        {"params", T_REC, 0, 0}}},
    {"instance", op_instance, 0, "place a model: a reference with a transform, not a copy", {{"name", T_STR, PR, 0}, {"of", T_PATH, REQ, 0},
        {"at", T_VEC3, 0, 0}, {"rotate", T_VEC3, 0, 0}, {"scale", T_NUM_OR_VEC3, 0, 0}, {"params", T_REC, 0, 0}}},
    {"texture", op_texture, 0, "declare a texture: an image file, or a bake target", {{"name", T_STR, PR, 0}, {"file", T_PATH, 0, 0},
        {"size", T_VEC2, 0, 0}, {"tile", T_NUM_OR_VEC2, 0, 0}, {"space", T_ENUM, 0, "srgb|linear"}, {"key", T_INT, 0, 0}}},
    {"cursorTo", op_cursor_to, 0, "place the 3D cursor", {{"point", T_VEC3, PR, 0}}},
    {"cursorToSelected", op_cursor_to_selected, 0, "3D cursor to the selection", {{"pivot", T_ENUM, 0, "median|bounds"}}},

    /* ---------------------------------------------------------------- primitives */
    {"add.plane", op_add_plane, 0, "a quad facing +Z", {{"size", T_NUM_OR_VEC2, 0, 0}, PLACE}},
    {"add.face", op_add_face, 0, "one face through the given corners", {{"corners", T_POINTS, PR, 0}, PLACE}},
    {"add.faces", op_add_faces, 0, "a face for each list of corners", {{"faces", T_FACES, PR, 0}, PLACE}},
    {"add.loft", op_add_loft, 0, "a surface through outlines, one after the other; an outline of one point closes it to a tip",
        {{"outlines", T_FACES, PR, 0}, {"closed", T_BOOL, 0, 0}, {"cap", T_ENUM, 0, CAPS}, {"capStart", T_ENUM, 0, CAPS},
        {"capEnd", T_ENUM, 0, CAPS}, PLACE}},
    {"add.grid", op_add_grid, 0, "a grid of quads facing +Z", {{"size", T_NUM_OR_VEC2, 0, 0}, {"divisions", T_INT_OR_VEC2, 0, 0}, PLACE}},
    {"add.cube", op_add_cube, 0, "a box", {{"size", T_NUM_OR_VEC3, 0, 0}, {"divisions", T_INT_OR_VEC3, 0, 0}, PLACE}},
    {"add.cylinder", op_add_cylinder, 0, "a cylinder", {{"segments", T_INT, 0, 0}, {"radius", T_NUM, 0, 0}, {"depth", T_NUM, 0, 0},
        {"rings", T_INT, 0, 0}, {"cap", T_ENUM, 0, CAPS}, {"capTop", T_ENUM, 0, CAPS}, {"capBottom", T_ENUM, 0, CAPS}, ROUND}},
    {"add.cone", op_add_cone, 0, "a cone or frustum", {{"segments", T_INT, 0, 0}, {"radius", T_NUM, 0, 0}, {"radiusTop", T_NUM, 0, 0},
        {"depth", T_NUM, 0, 0}, {"cap", T_ENUM, 0, CAPS}, ROUND}},
    {"add.circle", op_add_circle, 0, "a ring of vertices", {{"segments", T_INT, 0, 0}, {"radius", T_NUM, 0, 0}, {"fill", T_ENUM, 0, CAPS}, ROUND}},
    {"add.uvSphere", op_add_uvsphere, 0, "a UV sphere", {{"segments", T_INT, 0, 0}, {"rings", T_INT, 0, 0}, {"radius", T_NUM, 0, 0}, ROUND}},
    {"add.quadSphere", op_add_quadsphere, 0, "a subdivided cube projected onto a sphere", {{"divisions", T_INT, 0, 0}, {"radius", T_NUM, 0, 0}, PLACE}},
    {"add.torus", op_add_torus, 0, "a torus", {{"radius", T_NUM, 0, 0}, {"minorRadius", T_NUM, 0, 0}, {"segments", T_INT, 0, 0},
        {"minorSegments", T_INT, 0, 0}, ROUND}},

    /* ---------------------------------------------------------------- selection */
    {"select.all", op_select_all, 0, "select every face", {{"mode", T_ENUM, POS, "face|edge|vert"}}},
    {"select.none", op_select_none, 0, "clear the selection", {{0, 0, 0, 0}}},
    {"select.invert", op_select_invert, 0, "invert the selection", {{0, 0, 0, 0}}},
    {"select.faces", op_select_faces, K_FACE, "select faces by direction, predicate, tag, material, side count or position",
        {{"normal", T_DIRS, POS, 0}, {"tol", T_NUM, 0, 0}, {"where", T_PRED, 0, 0}, {"tag", T_STRS, 0, 0}, {"material", T_STR, 0, 0},
         {"sides", T_INT, 0, 0}, {"near", T_POINTS, 0, 0}, COMBINE}},
    {"select.edges", op_select_edges, K_EDGE, "select edges",
        {{"where", T_PRED, 0, 0}, {"axis", T_AXIS, 0, 0}, {"boundary", T_BOOL, 0, 0}, {"sharp", T_BOOL, 0, 0}, {"angle", T_NUM, 0, 0},
         {"tag", T_STRS, 0, 0}, {"near", T_POINTS, 0, 0}, COMBINE}},
    {"select.verts", op_select_verts, K_VERT, "select vertices", {{"where", T_PRED, 0, 0}, {"tag", T_STRS, 0, 0}, {"near", T_POINTS, 0, 0}, COMBINE}},
    {"select.tagged", op_select_tagged, 0, "select the faces with a tag, or any of several", {{"tag", T_STRS, PR, 0}, COMBINE}},
    {"select.last", op_select_last, 0, "select a group the previous operation made", {{"group", T_STR, PR, 0}, COMBINE}},
    {"select.linked", op_select_linked, 0, "grow the selection to whole connected parts", {{0, 0, 0, 0}}},
    {"select.grow", op_select_grow, 0, "grow the selection by neighbours", {{"steps", T_INT, POS, 0}}},
    {"select.shrink", op_select_shrink, 0, "shrink the selection", {{"steps", T_INT, POS, 0}}},
    {"select.boundary", op_select_boundary, 0, "the border edges of the selected faces", {{0, 0, 0, 0}}},
    {"select.loop", op_select_loop, 0, "the edge loop through the edge nearest a point", {{"near", T_POINTS, PR, 0}, {"add", T_BOOL, 0, 0}, {"expect", T_INT, 0, 0}}},
    {"select.ring", op_select_ring, 0, "the edge ring through the edge nearest a point", {{"near", T_POINTS, PR, 0}, {"add", T_BOOL, 0, 0}, {"expect", T_INT, 0, 0}}},
    {"select.mode", op_select_mode, 0, "convert the selection to faces, edges or vertices", {{"mode", T_ENUM, PR, "face|edge|vert"}}},

    /* ---------------------------------------------------------------- transforms */
    {"move", op_move, 0, "move the selection, by a vector or along single axes", {{"offset", T_VEC3, POS, 0}, AXES, {"near", T_POINTS, 0, 0}, FALLOFF}},
    {"scale", op_scale, 0, "scale the selection, evenly or along single axes", {{"factor", T_NUM_OR_VEC3, POS, 0}, AXES, {"pivot", T_PIVOT, 0, 0}, FALLOFF}},
    {"rotate", op_rotate, 0, "rotate the selection around an axis", {{"axis", T_DIR, POS, 0}, {"degrees", T_NUM, POS, 0}, AXES, {"pivot", T_PIVOT, 0, 0}, FALLOFF}},
    {"align", op_align, 0, "set a coordinate of every selected vertex", {{"x", T_NUM, 0, 0}, {"y", T_NUM, 0, 0}, {"z", T_NUM, 0, 0}, {"near", T_POINTS, 0, 0}}},
    {"snap", op_snap, 0, "snap the selected vertices to a grid", {{"grid", T_NUM, PR, 0}, {"round", T_ENUM, 0, "nearest|zero"}}},
    {"moveTo", op_move_to, 0, "move the selection so its pivot lands on a point",
        {{"target", T_POINT_OR_CURSOR, PR, 0}, {"pivot", T_ENUM, 0, "median|bounds|origin"}, {"near", T_POINTS, 0, 0}}},
    {"drag", op_drag, 0, "pull a corner from where it is to where it goes", {{"from", T_VEC3, PR, 0}, {"to", T_VEC3, PR, 0}}},
    {"push", op_push, 0, "move selected vertices along their normals", {{"distance", T_NUM, PR, 0}}},
    {"randomize", op_randomize, 0, "jitter selected vertices (seeded)", {{"amount", T_NUM, PR, 0}, {"seed", T_INT, 0, 0}, {"normal", T_BOOL, 0, 0}}},

    /* ---------------------------------------------------------------- topology */
    {"extrude", op_extrude, 0, "extrude faces (or boundary/loose edges)", {{"amount", T_NUM_OR_VEC3, PR, 0}, {"mode", T_ENUM, 0, "region|normals|individual"}}},
    {"inset", op_inset, 0, "inset faces", {{"thickness", T_NUM, PR, 0}, {"depth", T_NUM, 0, 0}, {"individual", T_BOOL, 0, 0}}},
    {"loopCut", op_loop_cut, 0, "cut quad rings", {{"x", T_NUMS, 0, 0}, {"y", T_NUMS, 0, 0}, {"z", T_NUMS, 0, 0}, {"near", T_VEC3, 0, 0},
        {"cuts", T_INT, 0, 0}, {"selected", T_BOOL, 0, 0}}},
    {"subdivide", op_subdivide, 0, "grid-split the selected faces, or cut the selected edges", {{"cuts", T_INT, POS, 0}}},
    {"bevel", op_bevel, 0, "bevel the selected edges", {{"width", T_NUM, PR, 0}, {"segments", T_INT, 0, 0}, {"angle", T_NUM, 0, 0}}},
    {"bridge", op_bridge, 0, "connect two edge loops or two face regions", {{0, 0, 0, 0}}},
    {"fill", op_fill, 0, "close boundary loops with a face, or the gap a chain of edges leaves, or make a face of the selected vertices", {{0, 0, 0, 0}}},
    {"gridFill", op_grid_fill, 0, "close a boundary loop with a grid of quads", {{0, 0, 0, 0}}},
    {"delete", op_delete, 0, "delete the selection", {{"only", T_ENUM, POS, "faces|edges|verts"}}},
    {"dissolve", op_dissolve, 0, "remove the selected elements, merging the faces around them", {{0, 0, 0, 0}}},
    {"merge", op_merge, 0, "merge the selected vertices into one", {{"at", T_ENUM, POS, "center|first|last|cursor"}}},
    {"collapse", op_collapse, 0, "merge each connected group of selected edges, faces or vertices into its center", {{0, 0, 0, 0}}},
    {"weld", op_weld, 0, "merge selected vertices closer than a distance", {{"distance", T_NUM, POS, 0}}},
    {"bisect", op_bisect, 0, "cut the selected faces along planes", {{"x", T_NUMS, 0, 0}, {"y", T_NUMS, 0, 0}, {"z", T_NUMS, 0, 0},
        {"at", T_VEC3, 0, 0}, {"normal", T_DIR, 0, 0}, {"clear", T_ENUM, 0, "none|outer|inner"}}},
    {"duplicate", op_duplicate, 0, "copy the selected faces; the copy becomes the selection", {{0, 0, 0, 0}}},
    {"split", op_split, 0, "disconnect the selected faces from the rest, where they are", {{0, 0, 0, 0}}},
    {"flip", op_flip, 0, "reverse the winding of the selected faces", {{0, 0, 0, 0}}},
    {"triangulate", op_triangulate, 0, "split the selected faces into triangles", {{0, 0, 0, 0}}},
    {"connect", op_connect, 0, "split each face between its two selected corners, or the two near points (an editor's connect)", {{"near", T_POINTS, 0, 0}}},
    {"knife", op_knife, 0, "cut the faces along a line drawn on them, from point to point (an editor's knife)",
        {{"path", T_LINE, PR, 0}, {"selected", T_BOOL, 0, 0}}},
    {"rotateEdge", op_rotate_edge, 0, "turn each selected edge between its two faces to the next corners (an editor's rotate edge)",
        {{"ccw", T_BOOL, 0, 0}}},
    {"poke", op_poke, 0, "fan each selected face around a new center vertex", {{"offset", T_NUM, POS, 0}}},
    {"circularize", op_circularize, 0, "move selected loops onto circles", {{"radius", T_NUM, 0, 0}}},
    {"spin", op_spin, 0, "lathe: sweep the selected edges around an axis", {{"axis", T_DIR, PR, 0}, {"degrees", T_NUM, PR, 0},
        {"steps", T_INT, REQ, 0}, {"center", T_POINT_OR_CURSOR, 0, 0}}},

    /* ---------------------------------------------------------------- modifiers (applied at once) */
    {"mirror", op_mirror, 0, "mirror geometry across a plane", {{"axis", T_AXIS, POS, 0}, {"at", T_NUM, 0, 0}, {"merge", T_NUM, 0, 0},
        {"selected", T_BOOL, 0, 0}}},
    {"symmetrize", op_symmetrize, 0, "make one half the mirror image of the other", {{"side", T_ENUM, POS, "-x|+x|-y|+y|-z|+z"},
        {"at", T_NUM, 0, 0}, {"merge", T_NUM, 0, 0}, {"selected", T_BOOL, 0, 0}}},
    {"array", op_array, 0, "copies in a row or around an axis", {{"count", T_INT, REQ, 0}, {"offset", T_VEC3, 0, 0}, {"rotate", T_REC, 0, 0},
        {"scale", T_NUM_OR_VEC3, 0, 0}, {"merge", T_NUM, 0, 0}}},
    {"solidify", op_solidify, 0, "give surfaces thickness", {{"thickness", T_NUM, PR, 0}, {"offset", T_NUM, 0, 0}}},
    {"subsurf", op_subsurf, 0, "Catmull-Clark subdivision", {{"levels", T_INT, POS, 0}}},
    {"twist", op_twist, 0, "twist around an axis", {{"degrees", T_NUM, PR, 0}, {"axis", T_AXIS, 0, 0}, {"from", T_NUM, 0, 0}, {"to", T_NUM, 0, 0},
        {"pivot", T_VEC3, 0, 0}}},
    {"taper", op_taper, 0, "scale across an axis, growing along it", {{"factor", T_NUM, PR, 0}, {"axis", T_AXIS, 0, 0}, {"from", T_NUM, 0, 0},
        {"to", T_NUM, 0, 0}, {"pivot", T_VEC3, 0, 0}}},
    {"bend", op_bend, 0, "bend along an axis", {{"degrees", T_NUM, PR, 0}, {"axis", T_AXIS, 0, 0}, {"toward", T_DIR, REQ, 0},
        {"from", T_NUM, 0, 0}, {"to", T_NUM, 0, 0}, {"pivot", T_VEC3, 0, 0}}},

    /* ---------------------------------------------------------------- attributes and shading */
    {"material", op_material, 0, "assign a material to the selected faces", {{"name", T_STR, PR, 0}}},
    {"material.define", op_material_define, 0, "set a material's properties", {{"name", T_STR, PR, 0}, {"color", T_VEC3, 0, 0},
        {"metallic", T_NUM, 0, 0}, {"roughness", T_NUM, 0, 0}, {"emit", T_VEC3, 0, 0}, {"texture", T_STR, 0, 0},
        {"alpha", T_ENUM, 0, "opaque|cutout|blend|add"}, {"from", T_PATH, 0, 0}, {"params", T_REC, 0, 0}}},
    {"material.import", op_material_import, 0, "bring in another model's materials, with their textures and animations",
        {{"file", T_PATH, PR, 0}, {"names", T_STRS, 0, 0}, {"prefix", T_STR, 0, 0}}},
    {"material.animate", op_material_animate, 0, "animate a material's UVs: a scroll, or a looping flipbook of frames",
        {{"name", T_STR, PR, 0}, {"scroll", T_VEC2, 0, 0}, {"frames", T_ANY, 0, 0}, {"pixels", T_BOOL, 0, 0}}},
    {"tag", op_tag, 0, "tag the selected faces", {{"name", T_STR, PR, 0}}},
    {"untag", op_untag, 0, "remove a tag from the selected faces", {{"name", T_STR, PR, 0}}},
    {"smooth", op_smooth, 0, "shade the selected faces smooth", {{"angle", T_NUM, 0, 0}, {"weighted", T_BOOL, 0, 0}}},
    {"paint", op_paint, 0, "color the selected faces, or the selected vertices on every face around them",
        {{"color", T_NUM_OR_VEC3, POS, 0}, {"alpha", T_NUM, 0, 0}, {"each", T_COLORS, 0, 0}, {"near", T_POINTS, 0, 0}}},
    {"flat", op_flat, 0, "shade the selected faces flat", {{0, 0, 0, 0}}},
    {"fan", op_fan, 0, "triangulate the selected faces as fans from their first corner (which diagonal a quad is split along)",
        {{"on", T_BOOL, POS, 0}, {"from", T_POINTS, 0, 0}, {"corner", T_NUMS, 0, 0}, {"along", T_LINES, 0, 0}}},
    {"markSharp", op_mark_sharp, 0, "mark the selected edges sharp", {{"on", T_BOOL, POS, 0}}},
    {"markSeam", op_mark_seam, 0, "mark the selected edges as UV seams", {{"on", T_BOOL, POS, 0}}},
    {"crease", op_crease, 0, "mark the selected edges creased (subsurf keeps them sharp)", {{"on", T_BOOL, POS, 0}}},

    /* ---------------------------------------------------------------- UVs (meters) */
    {"uv.box", op_uv_box, 0, "cube projection", {{"along", T_ENUM, 0, "x|y|z|long"}, {"scale", T_NUM, 0, 0}, {"offset", T_VEC2, 0, 0}, {"center", T_VEC2, 0, 0}}},
    {"uv.planar", op_uv_planar, 0, "planar projection", {{"normal", T_DIR, 0, 0}, {"along", T_DIR, 0, 0}, {"scale", T_NUM, 0, 0}, {"offset", T_VEC2, 0, 0}, {"center", T_VEC2, 0, 0}}},
    {"uv.cylinder", op_uv_cylinder, 0, "cylindrical projection", {{"axis", T_AXIS, 0, 0}, {"center", T_VEC3, 0, 0}, {"radius", T_NUM, 0, 0}}},
    {"uv.fit", op_uv_fit, 0, "map the selected faces onto a rectangle of the texture, or each onto one of its own", {{"pixels", T_RECTS, 0, 0}, {"rect", T_RECTS, 0, 0},
        {"project", T_ENUM, 0, "planar|none"}, {"rotate", T_INT, 0, 0}, {"flip", T_ENUM, 0, "none|u|v"}, {"individual", T_BOOL, 0, 0}, {"near", T_POINTS, 0, 0}}},
    {"uv.set", op_uv_set, 0, "map faces like a reference polygon (its corners and their UVs)", {{"at", T_POINTS, REQ, 0}, {"pixels", T_VEC2S, 0, 0},
        {"uv", T_VEC2S, 0, 0}, {"tol", T_NUM, 0, 0}, {"fan", T_BOOL, 0, 0}}},
    {"uv.corners", op_uv_corners, 0, "UVs for points: every corner of the selected faces at one of them gets its",
        {{"at", T_POINTS, REQ, 0}, {"pixels", T_VEC2S, 0, 0}, {"uv", T_VEC2S, 0, 0}, {"tol", T_NUM, 0, 0}}},
    {"uv.reset", op_uv_reset, 0, "every face shows the same picture, or each one of its own, corner by corner from its first corner",
        {{"pixels", T_OUTLINE_OR_LIST, 0, 0}, {"uv", T_OUTLINE_OR_LIST, 0, 0}, {"fan", T_BOOL, 0, 0}, {"near", T_POINTS, 0, 0}}},
    {"uv.unwrap", op_uv_unwrap, 0, "cut charts by angle and seams, project and pack them", {{"angle", T_NUM, 0, 0}, {"margin", T_NUM, 0, 0},
        {"pixels", T_RECT, 0, 0}, {"rect", T_RECT, 0, 0}}},
    {"uv.pack", op_uv_pack, 0, "pack the UV islands into a region at one texel density", {{"margin", T_NUM, 0, 0}, {"pixels", T_RECT, 0, 0},
        {"rect", T_RECT, 0, 0}, {"turn", T_BOOL, 0, 0}}},
    {"uv.flipbook", op_uv_flipbook, 0, "map a flipbook's frames, given as the corners' outlines on the texture, into UV layers",
        {{"name", T_STR, POS, 0}, {"layers", T_STRS, 0, 0}, {"pixels", T_OUTLINES, 0, 0}, {"uv", T_OUTLINES, 0, 0}}},
    {"uv.layer", op_uv_layer, 0, "make a UV layer (a UV map) the one UV operations write", {{"name", T_STR, PR, 0}}},
    {"uv.mirror", op_uv_mirror, 0, "take UVs from the mirror-image faces (share texture space)", {{"axis", T_AXIS, POS, 0}, {"at", T_NUM, 0, 0}}},
    {"uv.snap", op_uv_snap, 0, "snap UVs to the texture's pixels", {{"pixels", T_NUM, 0, 0}, {"round", T_ENUM, 0, "nearest|down"}}},
    {"uv.move", op_uv_move, 0, "move UVs, all or those a rule picks by where they are", {{"offset", T_VEC2, POS, 0}, {"pixels", T_VEC2, 0, 0}, {"where", T_PRED, 0, 0}}},
    {"uv.scale", op_uv_scale, 0, "scale UVs, about the origin or their middle", {{"factor", T_NUM_OR_VEC2, PR, 0},
        {"pivot", T_ENUM, 0, "origin|bounds"}, {"individual", T_BOOL, 0, 0}}},
    {"uv.rotate", op_uv_rotate, 0, "rotate UVs (clockwise in the image), about the origin or their middle", {{"degrees", T_NUM, PR, 0},
        {"pivot", T_ENUM, 0, "origin|bounds"}, {"individual", T_BOOL, 0, 0}}},

    /* ---------------------------------------------------------------- baking */
    {"bake", op_bake, 0, "render an object onto the selected faces' UVs, into a texture", {{"texture", T_STR, PR, 0}, {"from", T_STR, REQ, 0},
        {"map", T_ENUM, 0, "lit|albedo|ao|normal|roughness|metallic|emission|opacity|height"}, {"sun", T_DIR, 0, 0}, {"sunColor", T_VEC3, 0, 0}, {"sky", T_VEC3, 0, 0},
        {"ground", T_VEC3, 0, 0}, {"sunAngle", T_NUM, 0, 0}, {"aoDistance", T_NUM, 0, 0}, {"samples", T_INT, 0, 0},
        {"supersample", T_INT, 0, 0}, {"cage", T_NUM, 0, 0}, {"reach", T_NUM, 0, 0}, {"padding", T_INT, 0, 0}, {"seed", T_INT, 0, 0},
        {"floor", T_BOOL, 0, 0}, {"range", T_VEC2, 0, 0}}},
};

#undef POS
#undef REQ
#undef PR
#undef PLACE
#undef ROUND
#undef COMBINE
#undef FALLOFF
#undef CAPS

const opdef *ops_table(int *n) {
    *n = (int)(sizeof OPS / sizeof OPS[0]);
    return OPS;
}

int ops_find(const char *name) {
    int i, n = (int)(sizeof OPS / sizeof OPS[0]);
    for (i = 0; i < n; i++)
        if (!strcmp(OPS[i].name, name)) return i;
    return -1;
}

/* ------------------------------------------------------------------ public description */

static const char *type_name(const pdef *p) {
    switch (p->type) {
    case T_NUM: return "number";
    case T_INT: return "whole number";
    case T_BOOL: return "true | false";
    case T_STR: return "string";
    case T_ENUM: return p->enums;
    case T_VEC2: return "[u, v]";
    case T_VEC3: return "[x, y, z]";
    case T_NUM_OR_VEC3: return "number | [x, y, z]";
    case T_NUM_OR_VEC2: return "number | [x, y]";
    case T_DIR: return "'+x' | '-x' | ... | [x, y, z]";
    case T_AXIS: return "'x' | 'y' | 'z'";
    case T_POINT_OR_CURSOR: return "[x, y, z] | 'cursor'";
    case T_POINTS: return "[x, y, z] | list of points";
    case T_PRED: return "predicate e => bool";
    case T_NUMS: return "number | list of numbers";
    case T_STRS: return "string | list of strings";
    case T_REC: return "record {...}";
    case T_INT_OR_VEC3: return "whole number | [nx, ny, nz]";
    case T_INT_OR_VEC2: return "whole number | [nx, ny]";
    case T_RECT: return "[x0, y0, x1, y1]";
    case T_VEC2S: return "[x, y] | list of points";
    case T_OUTLINES: return "[[[x, y], ...], ...]";
    case T_OUTLINE_OR_LIST: return "[[x, y], ...] | [x0, y0, x1, y1] | list of them";
    case T_RECTS: return "[x0, y0, x1, y1] | list of rectangles";
    case T_COLORS: return "list of numbers or [r, g, b]";
    case T_FACES: return "[[[x, y, z], ...], ...]";
    case T_LINE: return "[[x, y, z], ...]";
    case T_LINES: return "[[x, y, z], ...] | list of lines";
    case T_PATH: return "'relative/path'";
    case T_PIVOT: return "'median' | 'bounds' | 'origin' | 'individual' | 'cursor' | [x, y, z]";
    case T_PAIRS: return "list of [tag, tag]";
    default: return "value";
    }
}

int plob_op_count(void) { return (int)(sizeof OPS / sizeof OPS[0]); }

plob_op_info plob_op(int i) {
    plob_op_info info;
    int k;
    memset(&info, 0, sizeof info);
    if (i < 0 || i >= plob_op_count()) return info;
    info.name = OPS[i].name;
    info.summary = OPS[i].summary;
    for (k = 0; k < PL_MAX_PARAMS && OPS[i].params[k].name; k++) {
        info.params[k].name = OPS[i].params[k].name;
        info.params[k].type = type_name(&OPS[i].params[k]);
        info.params[k].positional = (OPS[i].params[k].flags & P_POS) != 0;
        info.params[k].required = (OPS[i].params[k].flags & P_REQ) != 0;
    }
    info.nparams = k;
    return info;
}
