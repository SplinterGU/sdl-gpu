/* Images, image targets, blits, batches and readback: the operations of the interface.
   The corner and size rules are those of renderer_GL_common.inl. */

static GPU_bool check_blit(GPU_Renderer* renderer, const char* function, GPU_Image* image, GPU_Target* target)
{
    if(image == NULL || target == NULL)
    {
        GPU_PushErrorCode(function, GPU_ERROR_NULL_ARGUMENT, image == NULL ? "image" : "target");
        return GPU_FALSE;
    }
    if(renderer != image->renderer || renderer != target->renderer || renderer->current_context_target == NULL)
    {
        GPU_PushErrorCode(function, GPU_ERROR_USER_ERROR, "Mismatched renderer");
        return GPU_FALSE;
    }
    return target_tex(target) != NULL && target_tex(target)->res.image != VK_NULL_HANDLE;
}

// Texture coordinates and size of the source rect
static void source_coords(const GPU_Image* image, const GPU_Rect* src, float* st, float* w, float* h)
{
    float tw = image->texture_w, th = image->texture_h;
    if(src == NULL)
    {
        st[0] = st[1] = 0.0f;
        st[2] = image->w / tw;
        st[3] = image->h / th;
        *w = image->w;
        *h = image->h;
    }
    else
    {
        st[0] = src->x / tw;
        st[1] = src->y / th;
        st[2] = (src->x + src->w) / tw;
        st[3] = (src->y + src->h) / th;
        *w = src->w;
        *h = src->h;
    }
    if(image->using_virtual_resolution)
    {
        st[0] *= image->base_w / (float)image->w;
        st[1] *= image->base_h / (float)image->h;
        st[2] *= image->base_w / (float)image->w;
        st[3] *= image->base_h / (float)image->h;
    }
}

static void SDLCALL vk_Blit(GPU_Renderer* renderer, GPU_Image* image, GPU_Rect* src_rect, GPU_Target* target, float x, float y)
{
    float st[4], color[4], w, h, dx1, dy1, dx2, dy2, *v;

    if(!check_blit(renderer, "GPU_Blit", image, target))
        return;
    if(image->snap_mode == GPU_SNAP_POSITION || image->snap_mode == GPU_SNAP_POSITION_AND_DIMENSIONS)
    {
        x = floorf(x);
        y = floorf(y);
    }
    source_coords(image, src_rect, st, &w, &h);
    dx1 = x - w * image->anchor_x;
    dy1 = y - h * image->anchor_y;
    dx2 = x + w * (1.0f - image->anchor_x);
    dy2 = y + h * (1.0f - image->anchor_y);
    if(image->snap_mode == GPU_SNAP_DIMENSIONS || image->snap_mode == GPU_SNAP_POSITION_AND_DIMENSIONS)
    {
        float fraction = w / 2.0f - floorf(w / 2.0f);
        dx1 += fraction;
        dx2 += fraction;
        fraction = h / 2.0f - floorf(h / 2.0f);
        dy1 += fraction;
        dy2 += fraction;
    }
    if(renderer->coordinate_mode)
    {
        float temp = dy1;
        dy1 = dy2;
        dy2 = temp;
    }
    v = add_quad(renderer, image, target);
    if(v == NULL)
        return;
    quad_color(image, target, color);
    v = put_vertex(v, dx1, dy1, st[0], st[1], color);
    v = put_vertex(v, dx2, dy1, st[2], st[1], color);
    v = put_vertex(v, dx2, dy2, st[2], st[3], color);
    put_vertex(v, dx1, dy2, st[0], st[3], color);
}

static void SDLCALL vk_BlitTransformX(GPU_Renderer* renderer, GPU_Image* image, GPU_Rect* src_rect, GPU_Target* target, float x, float y, float pivot_x, float pivot_y, float degrees, float scaleX, float scaleY)
{
    float st[4], color[4], w, h, *v;
    float px[4], py[4];  // Corners: left-top, right-top, right-bottom, left-bottom
    float left, top, right, bottom;
    int i;

    if(!check_blit(renderer, "GPU_BlitTransformX", image, target))
        return;
    if(image->snap_mode == GPU_SNAP_POSITION || image->snap_mode == GPU_SNAP_POSITION_AND_DIMENSIONS)
    {
        x = floorf(x);
        y = floorf(y);
    }
    source_coords(image, src_rect, st, &w, &h);
    left = -pivot_x;
    top = -pivot_y;
    right = w - pivot_x;
    bottom = h - pivot_y;
    if(image->snap_mode == GPU_SNAP_DIMENSIONS || image->snap_mode == GPU_SNAP_POSITION_AND_DIMENSIONS)
    {
        float fraction = w / 2.0f - floorf(w / 2.0f);
        left += fraction;
        right += fraction;
        fraction = h / 2.0f - floorf(h / 2.0f);
        top += fraction;
        bottom += fraction;
    }
    if(renderer->coordinate_mode == 1)
    {
        float temp = top;
        top = bottom;
        bottom = temp;
    }
    if(scaleX != 1.0f || scaleY != 1.0f)
    {
        left *= scaleX;
        top *= scaleY;
        right *= scaleX;
        bottom *= scaleY;
    }
    px[0] = px[3] = left;
    px[1] = px[2] = right;
    py[0] = py[1] = top;
    py[2] = py[3] = bottom;
    if(degrees != 0.0f)
    {
        float c = cosf(degrees * (float)(M_PI / 180.0)), s = sinf(degrees * (float)(M_PI / 180.0));
        for(i = 0; i < 4; i++)
        {
            float tx = px[i];
            px[i] = tx * c - py[i] * s;
            py[i] = tx * s + py[i] * c;
        }
    }
    v = add_quad(renderer, image, target);
    if(v == NULL)
        return;
    quad_color(image, target, color);
    v = put_vertex(v, px[0] + x, py[0] + y, st[0], st[1], color);
    v = put_vertex(v, px[1] + x, py[1] + y, st[2], st[1], color);
    v = put_vertex(v, px[2] + x, py[2] + y, st[2], st[3], color);
    put_vertex(v, px[3] + x, py[3] + y, st[0], st[3], color);
}

static void SDLCALL vk_BlitTransform(GPU_Renderer* renderer, GPU_Image* image, GPU_Rect* src_rect, GPU_Target* target, float x, float y, float degrees, float scaleX, float scaleY)
{
    float w, h;
    if(image == NULL || target == NULL)
    {
        check_blit(renderer, "GPU_BlitTransform", image, target);
        return;
    }
    w = src_rect == NULL ? image->w : src_rect->w;
    h = src_rect == NULL ? image->h : src_rect->h;
    vk_BlitTransformX(renderer, image, src_rect, target, x, y, w * image->anchor_x, h * image->anchor_y, degrees, scaleX, scaleY);
}

static void SDLCALL vk_BlitRotate(GPU_Renderer* renderer, GPU_Image* image, GPU_Rect* src_rect, GPU_Target* target, float x, float y, float degrees)
{
    vk_BlitTransform(renderer, image, src_rect, target, x, y, degrees, 1.0f, 1.0f);
}

static void SDLCALL vk_BlitScale(GPU_Renderer* renderer, GPU_Image* image, GPU_Rect* src_rect, GPU_Target* target, float x, float y, float scaleX, float scaleY)
{
    vk_BlitTransform(renderer, image, src_rect, target, x, y, 0.0f, scaleX, scaleY);
}

static void SDLCALL vk_PrimitiveBatchV(GPU_Renderer* renderer, GPU_Image* image, GPU_Target* target, GPU_PrimitiveEnum primitive_type, unsigned short num_vertices, void* values, unsigned int num_indices, unsigned short* indices, GPU_BatchFlagEnum flags)
{
    int size_xy = (flags & GPU_BATCH_XYZ) == GPU_BATCH_XYZ ? 3 : (flags & GPU_BATCH_XY) ? 2 : 0;
    int size_st = (flags & GPU_BATCH_ST) ? 2 : 0;
    int size_color = (flags & (GPU_BATCH_RGBA | GPU_BATCH_RGBA8)) ? 4 : (flags & (GPU_BATCH_RGB | GPU_BATCH_RGB8)) ? 3 : 0;
    GPU_bool byte_color = (flags & (GPU_BATCH_RGB8 | GPU_BATCH_RGBA8)) != 0;
    int stride = (size_xy + size_st + (byte_color ? 0 : size_color)) * (int)sizeof(float) + (byte_color ? size_color : 0);
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipeline pipeline;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkBuffer vertex_buffer, index_buffer;
    VkDeviceSize vertex_offset, index_offset;
    float* v;
    Uint16* out;
    Uint32 count = 0, i;
    float default_color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

    if(num_vertices == 0 || values == NULL || size_xy == 0)
        return;
    if(target == NULL || renderer != target->renderer || (image != NULL && renderer != image->renderer))
    {
        GPU_PushErrorCode("GPU_PrimitiveBatchX", GPU_ERROR_USER_ERROR, "Missing target or mismatched renderer");
        return;
    }
    if(target_tex(target) == NULL || target_tex(target)->res.image == VK_NULL_HANDLE)
        return;
    if(indices == NULL)
        num_indices = num_vertices;
    flush_batch();

    if(image != NULL)
        quad_color(image, target, default_color);
    else if(target->use_color)
    {
        default_color[0] = target->color.r / 255.0f;
        default_color[1] = target->color.g / 255.0f;
        default_color[2] = target->color.b / 255.0f;
        default_color[3] = target->color.a / 255.0f;
    }

    v = (float*)frame_alloc((VkDeviceSize)num_vertices * FLOATS_PER_VERTEX * sizeof(float), &vertex_buffer, &vertex_offset);
    out = (Uint16*)frame_alloc(((VkDeviceSize)num_indices * 3 + 3) * sizeof(Uint16), &index_buffer, &index_offset);
    if(v == NULL || out == NULL)
        return;
    for(i = 0; i < num_vertices; i++, v += FLOATS_PER_VERTEX)
    {
        const Uint8* in = (const Uint8*)values + (size_t)i * stride;
        const float* f = (const float*)in;
        const Uint8* c = in + (size_xy + size_st) * sizeof(float);
        int k;

        v[0] = f[0];
        v[1] = f[1];
        v[2] = size_xy == 3 ? f[2] : 0.0f;
        v[3] = size_st ? f[size_xy] : 0.0f;
        v[4] = size_st ? f[size_xy + 1] : 0.0f;
        for(k = 0; k < 4; k++)
        {
            if(size_color == 0)
                v[5 + k] = default_color[k];
            else if(k >= size_color)
                v[5 + k] = 1.0f;
            else
                v[5 + k] = byte_color ? c[k] / 255.0f : ((const float*)c)[k];
        }
    }

    #define AT(n) (indices != NULL ? indices[n] : (Uint16)(n))
    switch(primitive_type)
    {
        case 0x0:  // GPU_POINTS
            topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
            for(i = 0; i < num_indices; i++)
                out[count++] = AT(i);
            break;
        case 0x1:  // GPU_LINES
            topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            for(i = 0; i + 1 < num_indices; i += 2)
            {
                out[count++] = AT(i);
                out[count++] = AT(i + 1);
            }
            break;
        case 0x2:  // GPU_LINE_LOOP
        case 0x3:  // GPU_LINE_STRIP
            topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            for(i = 1; i < num_indices; i++)
            {
                out[count++] = AT(i - 1);
                out[count++] = AT(i);
            }
            if(primitive_type == 0x2 && num_indices > 2)
            {
                out[count++] = AT(num_indices - 1);
                out[count++] = AT(0);
            }
            break;
        case 0x5:  // GPU_TRIANGLE_STRIP
            for(i = 2; i < num_indices; i++)
            {
                out[count++] = AT(i - 2 + (i & 1));
                out[count++] = AT(i - 1 - (i & 1));
                out[count++] = AT(i);
            }
            break;
        case 0x6:  // GPU_TRIANGLE_FAN
            for(i = 2; i < num_indices; i++)
            {
                out[count++] = AT(0);
                out[count++] = AT(i - 1);
                out[count++] = AT(i);
            }
            break;
        default:  // GPU_TRIANGLES
            for(i = 0; i < num_indices - num_indices % 3; i++)
                out[count++] = AT(i);
            break;
    }
    #undef AT

    if(image != NULL)
        set = image_set(image);
    pipeline = get_pipeline(renderer, image, target, topology, GPU_FALSE);
    if(count > 0 && record_state(renderer, target, pipeline, set, image))
    {
        VkCommandBuffer cmd = commands();
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer, &vertex_offset);
        vkCmdBindIndexBuffer(cmd, index_buffer, index_offset, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(cmd, count, 1, 0, 0, 0);
    }
}


/* ---------------------------------------------------------------- images */

static GPU_Image* SDLCALL vk_CreateImage(GPU_Renderer* renderer, Uint16 w, Uint16 h, GPU_FormatEnum format)
{
    SDL_Color white = { 255, 255, 255, 255 };
    GPU_Image* image;
    VkTex* tex;

    if((format != GPU_FORMAT_RGB && format != GPU_FORMAT_RGBA) || w == 0 || h == 0)
    {
        GPU_PushErrorCode("GPU_CreateImage", GPU_ERROR_DATA_ERROR, "The Vulkan renderer supports only RGB and RGBA images (%dx%d, format %d).", w, h, (int)format);
        return NULL;
    }
    tex = create_tex(w, h, format == GPU_FORMAT_RGB);
    if(tex == NULL)
        return NULL;
    image = (GPU_Image*)SDL_calloc(1, sizeof(GPU_Image));
    image->refcount = 1;
    image->renderer = renderer;
    image->context_target = renderer->current_context_target;
    image->format = format;
    image->num_layers = 1;
    image->bytes_per_pixel = format == GPU_FORMAT_RGB ? 3 : 4;
    image->anchor_x = renderer->default_image_anchor_x;
    image->anchor_y = renderer->default_image_anchor_y;
    image->color = white;
    image->use_blending = GPU_TRUE;
    image->blend_mode = GPU_GetBlendModeFromPreset(GPU_BLEND_NORMAL);
    image->filter_mode = GPU_FILTER_LINEAR;
    image->snap_mode = GPU_SNAP_POSITION_AND_DIMENSIONS;
    image->wrap_mode_x = image->wrap_mode_y = GPU_WRAP_NONE;
    image->data = tex;
    image->w = image->base_w = image->texture_w = w;
    image->h = image->base_h = image->texture_h = h;
    return image;
}

// Wraps a GPU_VulkanImage: SDL_gpu samples and copies it but does not own it
static GPU_Image* SDLCALL vk_CreateImageUsingTexture(GPU_Renderer* renderer, GPU_TextureHandle handle, GPU_bool take_ownership)
{
    const GPU_VulkanImage* external = (const GPU_VulkanImage*)handle;
    GPU_Image* image;
    VkTex* tex;

    if(external == NULL || external->image == 0 || external->view == 0 || external->w == 0 || external->h == 0)
    {
        GPU_PushErrorCode("GPU_CreateImageUsingTexture", GPU_ERROR_NULL_ARGUMENT, "The Vulkan renderer needs a GPU_VulkanImage with an image, a view and a size.");
        return NULL;
    }
    if(take_ownership)
    {
        GPU_PushErrorCode("GPU_CreateImageUsingTexture", GPU_ERROR_USER_ERROR, "The Vulkan renderer does not take ownership of images made elsewhere.");
        return NULL;
    }
    image = vk_CreateImage(renderer, 1, 1, GPU_FORMAT_RGBA);  // Everything but the Vulkan objects
    if(image == NULL)
        return NULL;
    tex = (VkTex*)image->data;
    retire_tex_resources(tex);
    tex->res.image = (VkImage)external->image;
    tex->res.view = (VkImageView)external->view;
    tex->res.w = external->w;
    tex->res.h = external->h;
    tex->res.levels = 1;
    tex->external = GPU_TRUE;
    image->w = image->base_w = image->texture_w = external->w;
    image->h = image->base_h = image->texture_h = external->h;
    return image;
}

static GPU_TextureHandle SDLCALL vk_GetTextureHandle(GPU_Renderer* renderer, GPU_Image* image)
{
    (void)renderer;
    if(image == NULL)
        return 0;
#if UINTPTR_MAX >= 0xFFFFFFFFFFFFFFFFu
    return (GPU_TextureHandle)((VkTex*)image->data)->res.image;
#else
    GPU_PushErrorCode("GPU_GetTextureHandle", GPU_ERROR_UNSUPPORTED_FUNCTION, "A VkImage does not fit in a GPU_TextureHandle on 32-bit systems.");
    return 0;
#endif
}

static GPU_Image* SDLCALL vk_CreateAliasImage(GPU_Renderer* renderer, GPU_Image* image)
{
    GPU_Image* result;
    (void)renderer;
    if(image == NULL)
        return NULL;
    result = (GPU_Image*)SDL_malloc(sizeof(GPU_Image));
    *result = *image;
    ((VkTex*)image->data)->refcount++;
    result->refcount = 1;
    result->is_alias = GPU_TRUE;
    result->target = NULL;
    return result;
}

static void SDLCALL vk_FreeImage(GPU_Renderer* renderer, GPU_Image* image)
{
    if(image == NULL)
        return;
    if(image->refcount > 1)
    {
        image->refcount--;
        return;
    }
    flush_batch_using((VkTex*)image->data);
    forget_unit_image(image);
    if(image->target != NULL)
    {
        GPU_Target* target = image->target;
        image->target = NULL;
        target->refcount = 1;
        target->image = NULL;
        vk_FreeTarget(renderer, target);
    }
    release_tex((VkTex*)image->data);
    SDL_free(image);
}

// The part of 'rect' inside a w x h area, or the whole area when 'rect' is null
static SDL_Rect clamp_rect(const GPU_Rect* rect, int w, int h)
{
    GPU_Rect r = rect != NULL ? *rect : GPU_MakeRect(0, 0, (float)w, (float)h);
    SDL_Rect result;
    if(r.x < 0) { r.w += r.x; r.x = 0; }
    if(r.y < 0) { r.h += r.y; r.y = 0; }
    if(r.x + r.w > w) r.w = w - r.x;
    if(r.y + r.h > h) r.h = h - r.y;
    result.x = (int)r.x;
    result.y = (int)r.y;
    result.w = SDL_max((int)r.w, 0);
    result.h = SDL_max((int)r.h, 0);
    return result;
}

static void SDLCALL vk_UpdateImage(GPU_Renderer* renderer, GPU_Image* image, const GPU_Rect* image_rect, SDL_Surface* surface, const GPU_Rect* surface_rect)
{
    SDL_Surface* rgba = surface;
    SDL_Rect to, from;
    (void)renderer;

    if(image == NULL || surface == NULL)
        return;
    if(surface->format->format != SDL_PIXELFORMAT_RGBA32)
        rgba = SDL_ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_RGBA32, 0);
    if(rgba == NULL)
        return;
    to = clamp_rect(image_rect, image->base_w, image->base_h);
    from = clamp_rect(surface_rect, rgba->w, rgba->h);
    flush_batch_using((VkTex*)image->data);
    upload_pixels((VkTex*)image->data, to.x, to.y, SDL_min(to.w, from.w), SDL_min(to.h, from.h),
                  (const Uint8*)rgba->pixels + (size_t)from.y * rgba->pitch + from.x * 4, rgba->pitch, 4);
    if(rgba != surface)
        SDL_FreeSurface(rgba);
}

static void SDLCALL vk_UpdateImageBytes(GPU_Renderer* renderer, GPU_Image* image, const GPU_Rect* image_rect, const unsigned char* bytes, int bytes_per_row)
{
    SDL_Rect to;
    (void)renderer;
    if(image == NULL || bytes == NULL)
        return;
    to = clamp_rect(image_rect, image->base_w, image->base_h);
    flush_batch_using((VkTex*)image->data);
    upload_pixels((VkTex*)image->data, to.x, to.y, to.w, to.h, bytes, bytes_per_row, image->bytes_per_pixel);
}

static GPU_Image* SDLCALL vk_CopyImageFromSurface(GPU_Renderer* renderer, SDL_Surface* surface, GPU_Rect* surface_rect)
{
    GPU_FormatEnum format = GPU_FORMAT_RGBA;
    GPU_Image* image;
    Uint32 key;
    int w, h;

    if(surface == NULL)
        return NULL;
    w = surface_rect == NULL ? surface->w : (int)surface_rect->w;
    h = surface_rect == NULL ? surface->h : (int)surface_rect->h;
    if(surface->w == 0 || surface->h == 0)
        return NULL;
    if(surface->format->Amask == 0 && SDL_GetColorKey(surface, &key) != 0 && !SDL_ISPIXELFORMAT_ALPHA(surface->format->format))
        format = GPU_FORMAT_RGB;
    image = vk_CreateImage(renderer, (Uint16)w, (Uint16)h, format);
    if(image != NULL)
        vk_UpdateImage(renderer, image, NULL, surface, surface_rect);
    return image;
}

static void SDLCALL vk_GenerateMipmaps(GPU_Renderer* renderer, GPU_Image* image)
{
    VkTex* tex;
    VkRes res;
    Uint32 levels = 1;
    (void)renderer;

    if(image == NULL)
        return;
    tex = (VkTex*)image->data;
    flush_batch_using(tex);
    while((tex->res.w >> levels) || (tex->res.h >> levels))
        levels++;
    if(tex->res.levels != levels)
    {
        memset(&res, 0, sizeof(res));
        if(!create_resources(&res, tex->res.w, tex->res.h, levels))
        {
            destroy_resources(&res);
            return;
        }
        copy_first_level(&tex->res, &res);
        retire_tex_resources(tex);
        tex->res = res;
    }
    fill_mipmaps(tex);
    image->has_mipmaps = GPU_TRUE;
}

static GPU_Image* SDLCALL vk_CopyImage(GPU_Renderer* renderer, GPU_Image* image)
{
    GPU_Image* result;

    if(image == NULL)
        return NULL;
    flush_batch_using((VkTex*)image->data);  // It may be drawn into
    result = vk_CreateImage(renderer, image->texture_w, image->texture_h, image->format);
    if(result == NULL)
        return NULL;
    copy_first_level(&((VkTex*)image->data)->res, &((VkTex*)result->data)->res);
    result->color = image->color;
    result->use_blending = image->use_blending;
    result->blend_mode = image->blend_mode;
    result->filter_mode = image->filter_mode;
    result->snap_mode = image->snap_mode;
    result->wrap_mode_x = image->wrap_mode_x;
    result->wrap_mode_y = image->wrap_mode_y;
    if(image->using_virtual_resolution)
    {
        result->w = image->w;
        result->h = image->h;
        result->using_virtual_resolution = GPU_TRUE;
    }
    if(image->has_mipmaps)
        vk_GenerateMipmaps(renderer, result);
    return result;
}

static GPU_bool SDLCALL vk_ReplaceImage(GPU_Renderer* renderer, GPU_Image* image, SDL_Surface* surface, const GPU_Rect* surface_rect)
{
    VkTex* tex;
    VkRes res;
    SDL_Rect from;

    if(image == NULL || surface == NULL)
        return GPU_FALSE;
    from = clamp_rect(surface_rect, surface->w, surface->h);
    if(from.w <= 0 || from.h <= 0)
        return GPU_FALSE;
    flush_batch_using((VkTex*)image->data);
    memset(&res, 0, sizeof(res));
    if(!create_resources(&res, from.w, from.h, 1))
    {
        destroy_resources(&res);
        return GPU_FALSE;
    }
    tex = (VkTex*)image->data;
    retire_tex_resources(tex);
    tex->res = res;
    if(!image->using_virtual_resolution)
    {
        image->w = (Uint16)from.w;
        image->h = (Uint16)from.h;
    }
    image->base_w = image->texture_w = (Uint16)from.w;
    image->base_h = image->texture_h = (Uint16)from.h;
    image->has_mipmaps = GPU_FALSE;
    vk_UpdateImage(renderer, image, NULL, surface, surface_rect);
    if(image->target != NULL)
    {
        GPU_Target* target = image->target;
        if(!target->using_virtual_resolution)
        {
            target->w = image->base_w;
            target->h = image->base_h;
        }
        target->base_w = image->texture_w;
        target->base_h = image->texture_h;
        target->viewport = GPU_MakeRect(0, 0, target->w, target->h);
    }
    return GPU_TRUE;
}

static GPU_Target* SDLCALL vk_GetTarget(GPU_Renderer* renderer, GPU_Image* image)
{
    GPU_Target* target;

    if(image == NULL)
        return NULL;
    if(image->target != NULL)
        return image->target;
    if(((VkTex*)image->data)->external)
    {
        GPU_PushErrorCode("GPU_GetTarget", GPU_ERROR_UNSUPPORTED_FUNCTION, "An image made with GPU_CreateImageUsingTexture() cannot be drawn to.");
        return NULL;
    }
    target = (GPU_Target*)SDL_calloc(1, sizeof(GPU_Target));
    target->renderer = renderer;
    target->context_target = renderer->current_context_target;
    target->image = image;
    target->w = image->w;
    target->h = image->h;
    target->base_w = image->texture_w;
    target->base_h = image->texture_h;
    target->using_virtual_resolution = image->using_virtual_resolution;
    target->viewport = GPU_MakeRect(0, 0, target->w, target->h);
    target->matrix_mode = GPU_MODEL;
    GPU_InitMatrixStack(&target->projection_matrix);
    GPU_InitMatrixStack(&target->view_matrix);
    GPU_InitMatrixStack(&target->model_matrix);
    target->camera = GPU_GetDefaultCamera();
    target->use_camera = GPU_TRUE;
    GPU_ResetProjection(target);
    target->use_depth_write = GPU_TRUE;
    target->clip_rect = GPU_MakeRect(0, 0, target->w, target->h);
    image->target = target;
    return target;
}

static void SDLCALL vk_SetImageFilter(GPU_Renderer* renderer, GPU_Image* image, GPU_FilterEnum filter)
{
    if(image == NULL || renderer != image->renderer || filter > GPU_FILTER_LINEAR_MIPMAP)
        return;
    flush_batch_using((VkTex*)image->data);
    image->filter_mode = filter;  // The descriptor set follows on the next draw
}

static void SDLCALL vk_SetWrapMode(GPU_Renderer* renderer, GPU_Image* image, GPU_WrapEnum wrap_mode_x, GPU_WrapEnum wrap_mode_y)
{
    if(image == NULL || renderer != image->renderer || wrap_mode_x > GPU_WRAP_MIRRORED || wrap_mode_y > GPU_WRAP_MIRRORED)
        return;
    flush_batch_using((VkTex*)image->data);
    image->wrap_mode_x = wrap_mode_x;
    image->wrap_mode_y = wrap_mode_y;
}


/* ---------------------------------------------------------------- readback */

// A surface of the given image format from RGBA rows 'pitch' bytes apart (negative: bottom to top)
static SDL_Surface* make_surface(const Uint8* rows, int pitch, int w, int h, GPU_bool rgb)
{
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, rgb ? 24 : 32, rgb ? SDL_PIXELFORMAT_RGB24 : SDL_PIXELFORMAT_RGBA32);
    int x, y;

    if(surface == NULL)
        return NULL;
    for(y = 0; y < h; y++, rows += pitch)
    {
        Uint8* out = (Uint8*)surface->pixels + (size_t)y * surface->pitch;
        if(!rgb)
            memcpy(out, rows, (size_t)w * 4);
        else
        {
            for(x = 0; x < w; x++, out += 3)
                memcpy(out, rows + x * 4, 3);
        }
    }
    return surface;
}

static SDL_Surface* SDLCALL vk_CopySurfaceFromTarget(GPU_Renderer* renderer, GPU_Target* target)
{
    VkTex* tex = target_tex(target);
    SDL_Surface* surface = NULL;
    Uint8* data;
    (void)renderer;

    if(tex == NULL || tex->res.image == VK_NULL_HANDLE)
    {
        GPU_PushErrorCode("GPU_CopySurfaceFromTarget", GPU_ERROR_DATA_ERROR, "Invalid target.");
        return NULL;
    }
    flush_batch();
    data = read_pixels(tex, 0, 0, tex->res.w, tex->res.h);
    if(data != NULL)
    {
        // The GL renderers return the rows of image targets bottom to top
        if(target->context != NULL)
            surface = make_surface(data, tex->res.w * 4, tex->res.w, tex->res.h, tex->opaque);
        else
            surface = make_surface(data + (size_t)(tex->res.h - 1) * tex->res.w * 4, -tex->res.w * 4, tex->res.w, tex->res.h, tex->opaque);
        SDL_free(data);
    }
    return surface;
}

static SDL_Surface* SDLCALL vk_CopySurfaceFromImage(GPU_Renderer* renderer, GPU_Image* image)
{
    VkTex* tex;
    SDL_Surface* surface = NULL;
    Uint8* data;
    int w, h;
    (void)renderer;

    if(image == NULL || image->w < 1 || image->h < 1)
        return NULL;
    tex = (VkTex*)image->data;
    w = image->using_virtual_resolution ? image->texture_w : image->w;
    h = image->using_virtual_resolution ? image->texture_h : image->h;
    flush_batch();
    data = read_pixels(tex, 0, 0, tex->res.w, tex->res.h);
    if(data != NULL)
    {
        surface = make_surface(data, tex->res.w * 4, SDL_min(w, tex->res.w), SDL_min(h, tex->res.h), tex->opaque);
        SDL_free(data);
    }
    return surface;
}

static GPU_Image* SDLCALL vk_CopyImageFromTarget(GPU_Renderer* renderer, GPU_Target* target)
{
    SDL_Surface* surface;
    GPU_Image* image;

    if(target == NULL)
        return NULL;
    if(target->image != NULL)
        return vk_CopyImage(renderer, target->image);
    surface = vk_CopySurfaceFromTarget(renderer, target);
    image = vk_CopyImageFromSurface(renderer, surface, NULL);
    SDL_FreeSurface(surface);
    return image;
}

static GPU_bool SDLCALL vk_SaveImage(GPU_Renderer* renderer, GPU_Image* image, const char* filename, GPU_FileFormatEnum format)
{
    SDL_Surface* surface;
    GPU_bool result;

    if(image == NULL || filename == NULL)
        return GPU_FALSE;
    surface = vk_CopySurfaceFromImage(renderer, image);
    if(surface == NULL)
        return GPU_FALSE;
    result = GPU_SaveSurface(surface, filename, format);
    SDL_FreeSurface(surface);
    return result;
}

static SDL_Color SDLCALL vk_GetPixel(GPU_Renderer* renderer, GPU_Target* target, Sint16 x, Sint16 y)
{
    SDL_Color result = { 0, 0, 0, 0 };
    VkTex* tex;
    Uint8* data;

    if(target == NULL || renderer != target->renderer || x < 0 || y < 0 || x >= target->w || y >= target->h)
        return result;
    tex = target_tex(target);
    if(tex == NULL || x >= tex->res.w || y >= tex->res.h)
        return result;
    flush_batch();
    // glReadPixels counts rows from the bottom of the window
    data = read_pixels(tex, x, target->context != NULL ? tex->res.h - 1 - y : y, 1, 1);
    if(data != NULL)
    {
        result.r = data[0];
        result.g = data[1];
        result.b = data[2];
        result.a = data[3];
        SDL_free(data);
    }
    return result;
}
