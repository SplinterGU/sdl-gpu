/* Shapes: the geometry is computed by the same code as in the GL renderers
   (renderer_shapes_GL_common.inl).  This file gives it what it expects from them. */

#ifndef PI
#define PI 3.1415926f
#endif
#define RAD_PER_DEG 0.017453293f
#define DEG_PER_RAD 57.2957795f
#define GL_POINTS 0x0
#define GL_LINES 0x1
#define GL_TRIANGLES 0x4
#define GL_TRIANGLE_STRIP 0x5

#define GPU_BLIT_BUFFER_INIT_MAX_NUM_VERTICES 4000
#define GPU_BLIT_BUFFER_ABSOLUTE_MAX_VERTICES 60000
#define GPU_BLIT_BUFFER_FLOATS_PER_VERTEX 8  // x y, s t, r g b a
#define GPU_BLIT_BUFFER_VERTEX_OFFSET 0
#define GPU_BLIT_BUFFER_COLOR_OFFSET 4
#define SDL_GPU_SKIP_LINE_WIDTH

#define MIX_COLOR_COMPONENT_NORMALIZED_RESULT(a, b) ((a)/255.0f * (b)/255.0f)
#define GET_ALPHA(sdl_color) ((sdl_color).a)

#define SET_UNTEXTURED_VERTEX(x, y, r, g, b, a) \
    blit_buffer[vert_index] = x; \
    blit_buffer[vert_index+1] = y; \
    blit_buffer[color_index] = r; \
    blit_buffer[color_index+1] = g; \
    blit_buffer[color_index+2] = b; \
    blit_buffer[color_index+3] = a; \
    index_buffer[cdata->index_buffer_num_vertices++] = cdata->blit_buffer_num_vertices++; \
    vert_index += GPU_BLIT_BUFFER_FLOATS_PER_VERTEX; \
    color_index += GPU_BLIT_BUFFER_FLOATS_PER_VERTEX;

#define SET_UNTEXTURED_VERTEX_UNINDEXED(x, y, r, g, b, a) \
    blit_buffer[vert_index] = x; \
    blit_buffer[vert_index+1] = y; \
    blit_buffer[color_index] = r; \
    blit_buffer[color_index+1] = g; \
    blit_buffer[color_index+2] = b; \
    blit_buffer[color_index+3] = a; \
    vert_index += GPU_BLIT_BUFFER_FLOATS_PER_VERTEX; \
    color_index += GPU_BLIT_BUFFER_FLOATS_PER_VERTEX;

#define SET_INDEXED_VERTEX(offset) \
    index_buffer[cdata->index_buffer_num_vertices++] = blit_buffer_starting_index + (unsigned short)(offset);

#define SET_RELATIVE_INDEXED_VERTEX(offset) \
    index_buffer[cdata->index_buffer_num_vertices++] = cdata->blit_buffer_num_vertices + (unsigned short)(offset);

#define BEGIN_UNTEXTURED_SEGMENTS(x1, y1, x2, y2, r, g, b, a) \
    SET_UNTEXTURED_VERTEX(x1, y1, r, g, b, a); \
    SET_UNTEXTURED_VERTEX(x2, y2, r, g, b, a);

// Finish previous triangles and start the next one
#define SET_UNTEXTURED_SEGMENTS(x1, y1, x2, y2, r, g, b, a) \
    SET_UNTEXTURED_VERTEX(x1, y1, r, g, b, a); \
    SET_RELATIVE_INDEXED_VERTEX(-2); \
    SET_UNTEXTURED_VERTEX(x2, y2, r, g, b, a); \
    SET_RELATIVE_INDEXED_VERTEX(-2); \
    SET_RELATIVE_INDEXED_VERTEX(-2); \
    SET_RELATIVE_INDEXED_VERTEX(-1);

// Finish previous triangles
#define LOOP_UNTEXTURED_SEGMENTS() \
    SET_INDEXED_VERTEX(0); \
    SET_RELATIVE_INDEXED_VERTEX(-1); \
    SET_INDEXED_VERTEX(1); \
    SET_INDEXED_VERTEX(0);

#define END_UNTEXTURED_SEGMENTS(x1, y1, x2, y2, r, g, b, a) \
    SET_UNTEXTURED_VERTEX(x1, y1, r, g, b, a); \
    SET_RELATIVE_INDEXED_VERTEX(-2); \
    SET_UNTEXTURED_VERTEX(x2, y2, r, g, b, a); \
    SET_RELATIVE_INDEXED_VERTEX(-2);

static void flush_shapes(void)
{
    GPU_CONTEXT_DATA* cdata = vk.shapes;
    VkBuffer vertex_buffer, index_buffer;
    VkDeviceSize vertex_offset, index_offset;
    void* vertices;
    void* indices;

    if(cdata == NULL || cdata->index_buffer_num_vertices == 0)
        return;
    vertices = frame_alloc((VkDeviceSize)cdata->blit_buffer_num_vertices * GPU_BLIT_BUFFER_FLOATS_PER_VERTEX * sizeof(float), &vertex_buffer, &vertex_offset);
    indices = frame_alloc((VkDeviceSize)cdata->index_buffer_num_vertices * sizeof(Uint16), &index_buffer, &index_offset);
    if(vertices != NULL && indices != NULL && record_state(cdata->target->renderer, cdata->target, cdata->pipeline, VK_NULL_HANDLE, NULL))
    {
        VkCommandBuffer cmd = commands();
        memcpy(vertices, cdata->blit_buffer, (size_t)cdata->blit_buffer_num_vertices * GPU_BLIT_BUFFER_FLOATS_PER_VERTEX * sizeof(float));
        memcpy(indices, cdata->index_buffer, (size_t)cdata->index_buffer_num_vertices * sizeof(Uint16));
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer, &vertex_offset);
        vkCmdBindIndexBuffer(cmd, index_buffer, index_offset, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(cmd, cdata->index_buffer_num_vertices, 1, 0, 0, 0);
    }
    cdata->blit_buffer_num_vertices = 0;
    cdata->index_buffer_num_vertices = 0;
    vk.drawn++;
}

static GPU_bool growBlitBuffer(GPU_CONTEXT_DATA* cdata, unsigned int minimum_vertices_needed)
{
    unsigned int max = cdata->blit_buffer_max_num_vertices;
    float* buffer;

    if(minimum_vertices_needed >= GPU_BLIT_BUFFER_ABSOLUTE_MAX_VERTICES)
        return GPU_FALSE;
    if(max == 0)
        max = GPU_BLIT_BUFFER_INIT_MAX_NUM_VERTICES;
    while(max <= minimum_vertices_needed)
        max *= 2;
    max = SDL_min(max, GPU_BLIT_BUFFER_ABSOLUTE_MAX_VERTICES);
    buffer = (float*)SDL_realloc(cdata->blit_buffer, (size_t)max * GPU_BLIT_BUFFER_FLOATS_PER_VERTEX * sizeof(float));
    if(buffer == NULL)
        return GPU_FALSE;
    cdata->blit_buffer = buffer;
    cdata->blit_buffer_max_num_vertices = (unsigned short)max;
    return GPU_TRUE;
}

static GPU_bool growIndexBuffer(GPU_CONTEXT_DATA* cdata, unsigned int minimum_vertices_needed)
{
    unsigned int max = cdata->index_buffer_max_num_vertices;
    unsigned short* buffer;

    if(minimum_vertices_needed >= 4 * GPU_BLIT_BUFFER_ABSOLUTE_MAX_VERTICES)
        return GPU_FALSE;
    if(max == 0)
        max = GPU_BLIT_BUFFER_INIT_MAX_NUM_VERTICES;
    while(max <= minimum_vertices_needed)
        max *= 2;
    buffer = (unsigned short*)SDL_realloc(cdata->index_buffer, (size_t)max * sizeof(unsigned short));
    if(buffer == NULL)
        return GPU_FALSE;
    cdata->index_buffer = buffer;
    cdata->index_buffer_max_num_vertices = max;
    return GPU_TRUE;
}

static void makeContextCurrent(GPU_Renderer* renderer, GPU_Target* target)
{
    (void)renderer;
    (void)target;  // There is one window
}

static GPU_bool SetActiveTarget(GPU_Renderer* renderer, GPU_Target* target)
{
    (void)renderer;
    vk.shape_target = target;
    return target_tex(target) != NULL && target_tex(target)->res.image != VK_NULL_HANDLE;
}

static void prepareToRenderToTarget(GPU_Renderer* renderer, GPU_Target* target)
{
    (void)renderer;
    (void)target;
}

static void prepareToRenderShapes(GPU_Renderer* renderer, unsigned int shape)
{
    GPU_CONTEXT_DATA* cdata = (GPU_CONTEXT_DATA*)renderer->current_context_target->context->data;
    GPU_Target* target = vk.shape_target;
    VkPrimitiveTopology topology = shape == GL_POINTS ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST :
                                   shape == GL_LINES ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST :
                                   shape == GL_TRIANGLE_STRIP ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipeline pipeline = get_pipeline(renderer, NULL, target, topology, GPU_TRUE);

    flush_quads();
    // Strips cannot be appended to each other
    if(cdata->target != target || cdata->pipeline != pipeline || shape == GL_TRIANGLE_STRIP
       || memcmp(&cdata->viewport, &target->viewport, sizeof(GPU_Rect)) != 0)
        flush_shapes();
    cdata->target = target;
    cdata->pipeline = pipeline;
    cdata->viewport = target->viewport;
    vk.shapes = cdata;
}

// After the buffers have room, so that a flush to make it does not leave the new vertices unmarked
static void markShapesPending(GPU_Renderer* renderer)
{
    (void)renderer;
    mark_pending(target_tex(vk.shape_target));
    mark_units_pending();
}

#include "renderer_shapes_GL_common.inl"

#undef GL_POINTS
#undef GL_LINES
#undef GL_TRIANGLES
#undef GL_TRIANGLE_STRIP
