/* Command recording, per-frame memory and Vulkan images. */

static void destroy_resources(VkRes* res)
{
    vkDestroyFramebuffer(vk.device, res->framebuffer, NULL);
    vkDestroyImageView(vk.device, res->target_view, NULL);
    vkDestroyImageView(vk.device, res->view, NULL);
    vkDestroyImage(vk.device, res->image, NULL);
    vkFreeMemory(vk.device, res->memory, NULL);
    memset(res, 0, sizeof(*res));
}

static void collect_garbage(VkFrame* f)
{
    int i, p;
    for(i = 0; i < f->num_garbage; i++)
    {
        if(f->garbage[i].set != VK_NULL_HANDLE)
        {
            vkFreeDescriptorSets(vk.device, f->garbage[i].set_pool, 1, &f->garbage[i].set);
            for(p = 0; p < vk.num_pools; p++)
            {
                if(vk.pools[p] == f->garbage[i].set_pool)
                    vk.pool_used[p]--;
            }
        }
        vkDestroyPipeline(vk.device, f->garbage[i].pipeline, NULL);
        vkDestroyPipelineLayout(vk.device, f->garbage[i].layout, NULL);
        destroy_resources(&f->garbage[i].res);
    }
    f->num_garbage = 0;
}

// The command buffer of the current frame, waiting for its previous use first
static VkCommandBuffer commands(void)
{
    VkFrame* f = &vk.frames[vk.frame];
    if(!vk.recording)
    {
        VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        VkChunk* chunk;
        vkWaitForFences(vk.device, 1, &f->fence, VK_TRUE, UINT64_MAX);
        collect_garbage(f);
        for(chunk = f->chunks; chunk != NULL; chunk = chunk->next)
            chunk->used = 0;
        f->chunk = f->chunks;
        {
            int i;
            for(i = 0; i < f->num_shader_pools; i++)
                vkResetDescriptorPool(vk.device, f->shader_pools[i], 0);
            f->shader_pool = f->pool_sets = f->pool_samplers = 0;
        }
        vkResetCommandBuffer(f->cmd, 0);
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(f->cmd, &begin);
        vk.recording = GPU_TRUE;
    }
    return f->cmd;
}

static void add_garbage(const VkGarbage* item)
{
    VkFrame* f;
    commands();  // The item must live until this frame finishes
    f = &vk.frames[vk.frame];
    if(f->num_garbage == f->max_garbage)
    {
        f->max_garbage = f->max_garbage * 2 + 32;
        f->garbage = (VkGarbage*)SDL_realloc(f->garbage, f->max_garbage * sizeof(*item));
    }
    f->garbage[f->num_garbage++] = *item;
}

static void retire_set(VkTex* tex)
{
    VkGarbage item;
    if(tex->set == VK_NULL_HANDLE)
        return;
    memset(&item, 0, sizeof(item));
    item.set = tex->set;
    item.set_pool = tex->set_pool;
    add_garbage(&item);
    tex->set = VK_NULL_HANDLE;
}

static void retire_tex_resources(VkTex* tex)
{
    VkGarbage item;
    retire_set(tex);
    if(tex->external)
    {
        // Not ours: forget it.  The callers that replace it give it resources of its own
        memset(&tex->res, 0, sizeof(tex->res));
        tex->external = GPU_FALSE;
        return;
    }
    if(tex->res.image == VK_NULL_HANDLE)
        return;
    memset(&item, 0, sizeof(item));
    item.res = tex->res;
    add_garbage(&item);
    memset(&tex->res, 0, sizeof(tex->res));
}

static void memory_barrier(void)
{
    VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(commands(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 1, &barrier, 0, NULL, 0, NULL);
}

static void image_barrier(VkImage image, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
    barrier.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(commands(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
}

static void end_pass(void)
{
    if(vk.pass_tex != NULL)
    {
        vkCmdEndRenderPass(vk.frames[vk.frame].cmd);
        vk.pass_tex = NULL;
        memory_barrier();
    }
}

static void begin_pass(VkTex* tex)
{
    VkRenderPassBeginInfo begin = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    if(vk.pass_tex == tex)
        return;
    end_pass();
    begin.renderPass = vk.pass;
    begin.framebuffer = tex->res.framebuffer;
    begin.renderArea.extent.width = tex->res.w;
    begin.renderArea.extent.height = tex->res.h;
    vkCmdBeginRenderPass(commands(), &begin, VK_SUBPASS_CONTENTS_INLINE);
    vk.pass_tex = tex;
}

// Sends the recorded commands to the GPU. 'wait' and 'signal' may be null.
static GPU_bool submit(VkSemaphore wait, VkSemaphore signal)
{
    VkFrame* f = &vk.frames[vk.frame];
    VkSubmitInfo info = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;

    commands();
    end_pass();
    vkEndCommandBuffer(f->cmd);
    vk.recording = GPU_FALSE;
    info.commandBufferCount = 1;
    info.pCommandBuffers = &f->cmd;
    if(wait != VK_NULL_HANDLE)
    {
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &wait;
        info.pWaitDstStageMask = &stage;
    }
    if(signal != VK_NULL_HANDLE)
    {
        info.signalSemaphoreCount = 1;
        info.pSignalSemaphores = &signal;
    }
    vkResetFences(vk.device, 1, &f->fence);
    return vk_check(vkQueueSubmit(vk.queue, 1, &info, f->fence), "vkQueueSubmit");
}


/* ---------------------------------------------------------------- memory */

static int memory_type(Uint32 allowed, VkMemoryPropertyFlags wanted)
{
    Uint32 i;
    for(i = 0; i < vk.memory.memoryTypeCount; i++)
    {
        if((allowed & (1u << i)) && (vk.memory.memoryTypes[i].propertyFlags & wanted) == wanted)
            return (int)i;
    }
    return -1;
}

// A mapped buffer that the CPU writes (or reads, when 'readback')
static GPU_bool create_buffer(VkDeviceSize size, GPU_bool readback, VkBuffer* buffer, VkDeviceMemory* memory, void** map)
{
    VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkMemoryRequirements req;
    VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int type = -1;

    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
               | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
               | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if(!vk_check(vkCreateBuffer(vk.device, &info, NULL, buffer), "vkCreateBuffer"))
        return GPU_FALSE;
    vkGetBufferMemoryRequirements(vk.device, *buffer, &req);
    alloc.allocationSize = req.size;
    if(readback)
        type = memory_type(req.memoryTypeBits, flags | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if(type < 0)
        type = memory_type(req.memoryTypeBits, flags);
    alloc.memoryTypeIndex = type;
    return vk_check(vkAllocateMemory(vk.device, &alloc, NULL, memory), "vkAllocateMemory")
        && vk_check(vkBindBufferMemory(vk.device, *buffer, *memory, 0), "vkBindBufferMemory")
        && vk_check(vkMapMemory(vk.device, *memory, 0, VK_WHOLE_SIZE, 0, map), "vkMapMemory");
}

// Space in the current frame, valid until the frame is submitted and finishes
static Uint8* frame_alloc(VkDeviceSize size, VkBuffer* buffer, VkDeviceSize* offset)
{
    VkFrame* f;
    VkChunk* chunk;
    VkChunk* last = NULL;

    commands();
    f = &vk.frames[vk.frame];
    for(chunk = f->chunk; chunk != NULL; last = chunk, chunk = chunk->next)
    {
        if(chunk->used + size <= chunk->size)
            break;
    }
    if(chunk == NULL)
    {
        void* map;
        chunk = (VkChunk*)SDL_calloc(1, sizeof(*chunk));
        chunk->size = SDL_max(size, (VkDeviceSize)ARENA_CHUNK_SIZE);
        if(!create_buffer(chunk->size, GPU_FALSE, &chunk->buffer, &chunk->memory, &map))
        {
            SDL_free(chunk);
            return NULL;
        }
        chunk->map = (Uint8*)map;
        if(last != NULL)
            last->next = chunk;
        else if(f->chunks != NULL)
        {
            for(last = f->chunks; last->next != NULL; last = last->next) {}
            last->next = chunk;
        }
        else
            f->chunks = chunk;
    }
    f->chunk = chunk;
    *buffer = chunk->buffer;
    *offset = chunk->used;
    chunk->used += (size + 15) & ~(VkDeviceSize)15;  // Keep buffer copies and vertices aligned
    return chunk->map + *offset;
}


/* ---------------------------------------------------------------- images */

static GPU_bool create_view(const VkRes* res, Uint32 levels, VkImageView* view)
{
    VkImageViewCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    info.image = res->image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = TARGET_FORMAT;
    info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    info.subresourceRange.levelCount = levels;
    info.subresourceRange.layerCount = 1;
    return vk_check(vkCreateImageView(vk.device, &info, NULL, view), "vkCreateImageView");
}

// A new image, cleared to transparent black
static GPU_bool create_resources(VkRes* res, int w, int h, Uint32 levels)
{
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkMemoryRequirements req;
    VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkFramebufferCreateInfo framebuffer = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    VkClearColorValue zero = { { 0 } };
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 0, 1 };

    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = TARGET_FORMAT;
    info.extent.width = w;
    info.extent.height = h;
    info.extent.depth = info.arrayLayers = 1;
    info.mipLevels = levels;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
               | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    res->w = w;
    res->h = h;
    res->levels = levels;
    if(!vk_check(vkCreateImage(vk.device, &info, NULL, &res->image), "vkCreateImage"))
        return GPU_FALSE;
    vkGetImageMemoryRequirements(vk.device, res->image, &req);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if(!vk_check(vkAllocateMemory(vk.device, &alloc, NULL, &res->memory), "vkAllocateMemory")
       || !vk_check(vkBindImageMemory(vk.device, res->image, res->memory, 0), "vkBindImageMemory")
       || !create_view(res, levels, &res->view) || !create_view(res, 1, &res->target_view))
        return GPU_FALSE;
    framebuffer.renderPass = vk.pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &res->target_view;
    framebuffer.width = w;
    framebuffer.height = h;
    framebuffer.layers = 1;
    if(!vk_check(vkCreateFramebuffer(vk.device, &framebuffer, NULL, &res->framebuffer), "vkCreateFramebuffer"))
        return GPU_FALSE;

    end_pass();
    image_barrier(res->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    range.levelCount = levels;
    vkCmdClearColorImage(commands(), res->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    memory_barrier();
    return GPU_TRUE;
}

static VkTex* create_tex(int w, int h, GPU_bool opaque)
{
    VkTex* tex = (VkTex*)SDL_calloc(1, sizeof(*tex));
    tex->refcount = 1;
    tex->opaque = opaque;
    if(!create_resources(&tex->res, w, h, 1))
    {
        destroy_resources(&tex->res);
        SDL_free(tex);
        return NULL;
    }
    tex->next = vk.textures;
    if(vk.textures != NULL)
        vk.textures->prev = tex;
    vk.textures = tex;
    return tex;
}

static void release_tex(VkTex* tex)
{
    if(--tex->refcount > 0)
        return;
    if(tex->next != NULL)
        tex->next->prev = tex->prev;
    if(tex->prev != NULL)
        tex->prev->next = tex->next;
    else
        vk.textures = tex->next;
    retire_tex_resources(tex);
    SDL_free(tex);
}

static VkImageSubresourceLayers level_layers(Uint32 level)
{
    VkImageSubresourceLayers layers = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    layers.mipLevel = level;
    return layers;
}

// Writes a rectangle of the first level. 'bytes' has 3 or 4 bytes per pixel.
static void upload_pixels(VkTex* tex, int x, int y, int w, int h, const Uint8* bytes, int pitch, int bpp)
{
    VkBufferImageCopy region = { 0 };
    VkBuffer buffer;
    VkDeviceSize offset;
    Uint8* dst;
    int i, j;

    if(x < 0 || y < 0)
        return;
    w = SDL_min(w, tex->res.w - x);
    h = SDL_min(h, tex->res.h - y);
    if(w <= 0 || h <= 0)
        return;
    end_pass();
    dst = frame_alloc((VkDeviceSize)w * h * 4, &buffer, &offset);
    if(dst == NULL)
        return;
    for(j = 0; j < h; j++)
    {
        const Uint8* src = bytes + (size_t)j * pitch;
        Uint8* row = dst + (size_t)j * w * 4;
        if(bpp == 4 && !tex->opaque)
            memcpy(row, src, (size_t)w * 4);
        else
        {
            for(i = 0; i < w; i++, src += bpp, row += 4)
            {
                row[0] = src[0];
                row[1] = src[1];
                row[2] = src[2];
                row[3] = tex->opaque ? 255 : src[3];
            }
        }
    }
    region.bufferOffset = offset;
    region.imageSubresource = level_layers(0);
    region.imageOffset.x = x;
    region.imageOffset.y = y;
    region.imageExtent.width = w;
    region.imageExtent.height = h;
    region.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(commands(), buffer, tex->res.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    memory_barrier();
}

// RGBA pixels of a rectangle of the first level (SDL_free the result). Waits for the GPU.
static Uint8* read_pixels(VkTex* tex, int x, int y, int w, int h)
{
    VkBufferImageCopy region = { 0 };
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* map;
    Uint8* result = NULL;

    if(create_buffer((VkDeviceSize)w * h * 4, GPU_TRUE, &buffer, &memory, &map))
    {
        commands();
        end_pass();
        region.imageSubresource = level_layers(0);
        region.imageOffset.x = x;
        region.imageOffset.y = y;
        region.imageExtent.width = w;
        region.imageExtent.height = h;
        region.imageExtent.depth = 1;
        vkCmdCopyImageToBuffer(commands(), tex->res.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &region);
        memory_barrier();
        if(submit(VK_NULL_HANDLE, VK_NULL_HANDLE) && vk_check(vkQueueWaitIdle(vk.queue), "vkQueueWaitIdle"))
        {
            result = (Uint8*)SDL_malloc((size_t)w * h * 4);
            if(result != NULL)
                memcpy(result, map, (size_t)w * h * 4);
        }
    }
    vkDestroyBuffer(vk.device, buffer, NULL);
    vkFreeMemory(vk.device, memory, NULL);
    return result;
}

// Blits level 'level - 1' into 'level' for every level
static void fill_mipmaps(VkTex* tex)
{
    Uint32 level;
    int w = tex->res.w, h = tex->res.h;

    end_pass();
    for(level = 1; level < tex->res.levels; level++)
    {
        VkImageBlit region = { 0 };
        region.srcSubresource = level_layers(level - 1);
        region.srcOffsets[1].x = w;
        region.srcOffsets[1].y = h;
        w = SDL_max(w / 2, 1);
        h = SDL_max(h / 2, 1);
        region.dstSubresource = level_layers(level);
        region.dstOffsets[1].x = w;
        region.dstOffsets[1].y = h;
        region.srcOffsets[1].z = region.dstOffsets[1].z = 1;
        vkCmdBlitImage(commands(), tex->res.image, VK_IMAGE_LAYOUT_GENERAL, tex->res.image, VK_IMAGE_LAYOUT_GENERAL,
                       1, &region, VK_FILTER_LINEAR);
        memory_barrier();
    }
}

static void copy_first_level(const VkRes* from, const VkRes* to)
{
    VkImageCopy region = { 0 };
    end_pass();
    region.srcSubresource = region.dstSubresource = level_layers(0);
    region.extent.width = SDL_min(from->w, to->w);
    region.extent.height = SDL_min(from->h, to->h);
    region.extent.depth = 1;
    vkCmdCopyImage(commands(), from->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    memory_barrier();
}
