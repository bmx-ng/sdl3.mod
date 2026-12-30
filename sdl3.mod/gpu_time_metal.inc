// Apple GPUs sample render stages at pass boundaries. Reserve a unique
// pair for each encoder, including nested passes, until the queue drains.
enum { BMX_MAX_PASSES = 128 };
typedef struct {
    id<MTLCounterSampleBuffer> samples;
    unsigned phase, count;
    unsigned phases[BMX_MAX_PASSES];
} BMXMetalClock;

void *bmx_metal_clock_begin(SDL_GPUCommandBuffer *cmd)
{
    if (@available(macOS 11.0, iOS 14.0, *)) {
        MetalCommandBuffer *cb = (MetalCommandBuffer *)cmd;
        id<MTLDevice> dev = cb->handle.device;
        if (![dev supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) return NULL;
        for (id<MTLCounterSet> set in dev.counterSets) {
            if (![set.name isEqualToString:MTLCommonCounterSetTimestamp]) continue;
            MTLCounterSampleBufferDescriptor *desc = [MTLCounterSampleBufferDescriptor new];
            desc.counterSet = set;
            desc.storageMode = MTLStorageModeShared;
            desc.sampleCount = 2 * BMX_MAX_PASSES;
            id<MTLCounterSampleBuffer> buffer = [dev newCounterSampleBufferWithDescriptor:desc error:NULL];
            if (!buffer) break;
            BMXMetalClock *c = SDL_calloc(1, sizeof(*c));
            if (!c) break;
            c->samples = buffer;
            cb->diagnosticClock = c;
            return c;
        }
    }
    return NULL;
}

void bmx_metal_clock_mark(void *clock, SDL_GPUCommandBuffer *cmd, int index)
{
    BMXMetalClock *c = clock;
    c->phase = index;
    if (index == 3) ((MetalCommandBuffer *)cmd)->diagnosticClock = NULL;
}

static void BMX_MetalRender(BMXMetalClock *c, MTLRenderPassDescriptor *pass)
{
    if (@available(macOS 11.0, iOS 14.0, *)) {
        unsigned i = c->count++;
        if (i >= BMX_MAX_PASSES) return;
        c->phases[i] = c->phase;
        MTLRenderPassSampleBufferAttachmentDescriptor *a = pass.sampleBufferAttachments[0];
        a.sampleBuffer = c->samples;
        a.startOfVertexSampleIndex = i*2;
        a.endOfVertexSampleIndex = MTLCounterDontSample;
        a.startOfFragmentSampleIndex = MTLCounterDontSample;
        a.endOfFragmentSampleIndex = i*2+1;
    }
}

static id<MTLBlitCommandEncoder> BMX_MetalCopy(BMXMetalClock *c, id<MTLCommandBuffer> cmd)
{
    if (@available(macOS 11.0, iOS 14.0, *)) {
        unsigned i = c->count++;
        if (i < BMX_MAX_PASSES) {
            c->phases[i] = c->phase;
            MTLBlitPassDescriptor *pass = [MTLBlitPassDescriptor blitPassDescriptor];
            MTLBlitPassSampleBufferAttachmentDescriptor *a = pass.sampleBufferAttachments[0];
            a.sampleBuffer = c->samples;
            a.startOfEncoderSampleIndex = i*2;
            a.endOfEncoderSampleIndex = i*2+1;
            return [cmd blitCommandEncoderWithDescriptor:pass];
        }
    }
    return [cmd blitCommandEncoder];
}

static bool BMX_MetalResolve(BMXMetalClock *c, Sint64 *ns)
{
    if (@available(macOS 11.0, iOS 14.0, *)) {
        if (!c->count || c->count > BMX_MAX_PASSES || c->phase != 3) return false;
        NSData *data = [c->samples resolveCounterRange:NSMakeRange(0, 2*c->count)];
        if (data.length != 2*c->count*sizeof(MTLCounterResultTimestamp)) return false;
        const MTLCounterResultTimestamp *v = data.bytes;
        Uint64 first[4] = {0}, last[4] = {0};
        for (unsigned i = 0; i < c->count; ++i) {
            Uint64 a = v[i*2].timestamp, b = v[i*2+1].timestamp;
            if (!a || b < a || b == MTLCounterErrorValue) return false;
            for (int k = 0; k < 2; ++k) {
                unsigned j = k ? 3 : c->phases[i];
                if (!first[j] || a < first[j]) first[j] = a;
                if (b > last[j]) last[j] = b;
            }
        }
        for (int i = 0; i < 4; ++i) ns[i] = last[i] - first[i];
        return true;
    }
    return false;
}

bool bmx_metal_clock_end(void *clock, Sint64 *ns)
{
    BMXMetalClock *c = clock;
    bool ok = BMX_MetalResolve(c, ns);
    c->samples = nil;
    SDL_free(c);
    return ok;
}
