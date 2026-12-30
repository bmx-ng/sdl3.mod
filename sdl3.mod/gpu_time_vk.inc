// Private extension for a single diagnostic submission. Record four boundaries
// without changing the application's command buffer or synchronising its queue.
typedef struct {
    VulkanRenderer *r;
    VkQueryPool pool;
    PFN_vkGetQueryPoolResults results;
    PFN_vkDestroyQueryPool destroy;
    PFN_vkCmdWriteTimestamp stamp;
    Uint32 bits, first;
} BMXVkClock;

void *bmx_vk_clock_begin(SDL_GPUCommandBuffer *cmd, bool uploads)
{
    VulkanCommandBuffer *cb = (VulkanCommandBuffer *)cmd;
    VulkanRenderer *r = cb->renderer;
    Uint32 count = 0;
    r->vkGetPhysicalDeviceQueueFamilyProperties(r->physicalDevice, &count, NULL);
    if (r->queueFamilyIndex >= count) return NULL;
    VkQueueFamilyProperties *props = SDL_calloc(count, sizeof(*props));
    if (!props) return NULL;
    r->vkGetPhysicalDeviceQueueFamilyProperties(r->physicalDevice, &count, props);
    Uint32 bits = props[r->queueFamilyIndex].timestampValidBits;
    SDL_free(props);
    if (!bits || bits > 64 || !(r->physicalDeviceProperties.properties.limits.timestampPeriod > 0)) return NULL;
    BMXVkClock *c = SDL_calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->bits = bits;
    c->first = uploads ? 0 : 1;
    c->r = r;
#define BMX_VK(name) (PFN_##name)r->vkGetDeviceProcAddr(r->logicalDevice, #name)
    PFN_vkCreateQueryPool create = BMX_VK(vkCreateQueryPool);
    PFN_vkCmdResetQueryPool reset = BMX_VK(vkCmdResetQueryPool);
    c->results = BMX_VK(vkGetQueryPoolResults);
    c->destroy = BMX_VK(vkDestroyQueryPool);
    c->stamp = BMX_VK(vkCmdWriteTimestamp);
#undef BMX_VK
    VkQueryPoolCreateInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = 4;
    if (!create || !reset || !c->results || !c->destroy || !c->stamp ||
        create(r->logicalDevice, &info, NULL, &c->pool) != VK_SUCCESS) {
        SDL_free(c);
        return NULL;
    }
    reset(cb->commandBuffer, c->pool, 0, 4);
    c->stamp(cb->commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, c->pool, c->first);
    cb->diagnosticClock = c;
    return c;
}

void bmx_vk_clock_mark(void *clock, SDL_GPUCommandBuffer *cmd, int index)
{
    BMXVkClock *c = clock;
    if (index <= (int)c->first || index == 3) return;
    c->stamp(((VulkanCommandBuffer *)cmd)->commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->pool, index);
}

// The overlay draw callback runs inside the final render pass. Include
// the store and resource transitions by sampling after SDL closes that pass.
static void BMX_VulkanFinalStamp(VulkanCommandBuffer *cb)
{
    BMXVkClock *c = cb->diagnosticClock;
    c->stamp(cb->commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->pool, 3);
    cb->diagnosticClock = NULL;
}

// Caller has drained the queue. Never wait for an unwritten query.
bool bmx_vk_clock_end(void *clock, Sint64 *ns)
{
    BMXVkClock *c = clock;
    VkDevice device = c->r->logicalDevice;
    Uint64 values[4];
    bool ok = c->results(device, c->pool, c->first, 4 - c->first, sizeof(values) - c->first*sizeof(Uint64), values + c->first, sizeof(Uint64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
    if (ok) {
        Uint64 mask = (~(Uint64)0) >> (64 - c->bits);
        ns[0] = 0;
        for (int i = c->first; i < 3; ++i) {
            double delta = ((values[i+1] - values[i]) & mask) * (double)c->r->physicalDeviceProperties.properties.limits.timestampPeriod;
            if (!(delta < 1e12)) { ok = false; break; }
            ns[i] = (Sint64)(delta + 0.5);
        }
        if (ok) ns[3] = ns[0] + ns[1] + ns[2];
    }
    c->destroy(device, c->pool, NULL);
    SDL_free(c);
    return ok;
}
