// gfx-host: device loss as a state (CONTRACTS C3, §3 LOST). Loss is entered once, from the library's
// one queue submit (VK_ERROR_DEVICE_LOST from the driver, or GFXHOST_FAULT_DEVICE_LOST in a testing build), and is
// terminal in 1.0: every call not marked "survives loss" returns GFXHOST_E_DEVICE_LOST (GFXHOST__ALIVE), the
// survivors keep working so the port can read state, drain events and destroy.
// SPDX-License-Identifier: MIT
#include "api.h"

void gfxhost__device_lost(GfxhostInstance *inst, const char *why) {
    unsigned was = atomic_exchange_explicit(&inst->dev_state, GFXHOST_DEVICE_LOST, memory_order_acq_rel);
    if (was == GFXHOST_DEVICE_LOST) return;
    gfxhost__log(inst, GFXHOST_LOG_ERROR, "the Vulkan device is lost (%s): every call not marked \"survives loss\" "
                 "now returns GFXHOST_E_DEVICE_LOST; destroy the instance", why);
    gfxhost__event_post(inst, GFXHOST__EV_LOST_KIND, 0, 0);
#ifdef GFXHOST_TESTING
    if (inst->core_attached) gfxhost__bridge_lost();   // (CONTRACTS §1.9: an NVN call after loss is a no-op)
#endif
}

VkResult gfxhost__queue_present(GfxhostInstance *inst, const VkPresentInfoKHR *pi) {
    if (gfxhost__is_lost(inst)) return VK_ERROR_DEVICE_LOST;
    pthread_mutex_lock(&inst->submit_mu);   // (the same VkQueue)
    VkResult r = vkQueuePresentKHR(inst->vk.queue, pi);
    pthread_mutex_unlock(&inst->submit_mu);
    if (r == VK_ERROR_DEVICE_LOST) gfxhost__device_lost(inst, "vkQueuePresentKHR returned VK_ERROR_DEVICE_LOST");
    return r;
}

static int submit_fault(GfxhostInstance *inst) {   // 1: lost (already, or GFXHOST_FAULT_DEVICE_LOST fired now)
    if (gfxhost__is_lost(inst)) return 1;
    pthread_mutex_lock(&inst->lock);   // the fault table is serialised on inst->lock
    int fault = gfxhost__fault(&inst->fs, GFXHOST__FAULT_DEVICE_LOST);
    pthread_mutex_unlock(&inst->lock);
    if (fault) gfxhost__device_lost(inst, "GFXHOST_FAULT_DEVICE_LOST at a queue submit");
    return fault;
}

// (D51) the sparse layout's binds queued since the last submit go out first; 1: the submit waits on *sem >= *value
static int sparse_wait(GfxhostInstance *inst, VkSemaphore *sem, uint64_t *value) {
    return inst->gm_sq.on ? gfxhost__gmem_sparse_flush(inst, sem, value) : 0;
}

// (C4, D28) the core's submissions: the same fault point, lock and loss as gfxhost__queue_submit. (D51) A batch of
// sparse binds before it is waited on by the submit itself, as one more wait semaphore.
VkResult gfxhost__queue_submit2(GfxhostInstance *inst, const VkSubmitInfo2 *si, VkFence fence) {
    if (submit_fault(inst)) return VK_ERROR_DEVICE_LOST;
    VkSemaphore ss = VK_NULL_HANDLE;
    uint64_t sv = 0;
    VkSubmitInfo2 withw;
    VkSemaphoreSubmitInfo w[17];
    if (sparse_wait(inst, &ss, &sv) == 1) {
        uint32_t n = si->waitSemaphoreInfoCount;
        if (n < 16) {
            if (n) memcpy(w, si->pWaitSemaphoreInfos, n * sizeof *w);
            w[n] = (VkSemaphoreSubmitInfo){ .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = ss, .value = sv,
                                            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT };
            withw = *si, withw.waitSemaphoreInfoCount = n + 1, withw.pWaitSemaphoreInfos = w, si = &withw;
        } else {   // (no room: the host waits for the binds instead)
            VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &ss,
                                       .pValues = &sv };
            inst->vk.fn.WaitSemaphores(inst->vk.dev, &wi, UINT64_MAX);
        }
    }
    pthread_mutex_lock(&inst->submit_mu);
    VkResult r = inst->vk.fn.QueueSubmit2(inst->vk.queue, 1, si, fence);   // (r24: vkQueueSubmit2 or ...KHR)
    pthread_mutex_unlock(&inst->submit_mu);
    if (r == VK_ERROR_DEVICE_LOST) gfxhost__device_lost(inst, "vkQueueSubmit2 returned VK_ERROR_DEVICE_LOST");
    return r;
}

// (D51) A batch of sparse binds before it: each of the n batches may read guest memory and a wait covers only its own
// batch, so the host waits for the binds here (the library's own submits; the core's go through submit2)
VkResult gfxhost__queue_submit(GfxhostInstance *inst, uint32_t n, const VkSubmitInfo *submits, VkFence fence) {
    if (submit_fault(inst)) return VK_ERROR_DEVICE_LOST;
    VkSemaphore ss = VK_NULL_HANDLE;
    uint64_t sv = 0;
    if (sparse_wait(inst, &ss, &sv) == 1) {
        VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &ss,
                                   .pValues = &sv };
        inst->vk.fn.WaitSemaphores(inst->vk.dev, &wi, UINT64_MAX);
    }
    pthread_mutex_lock(&inst->submit_mu);   // VkQueue is externally synchronised
    VkResult r = vkQueueSubmit(inst->vk.queue, n, submits, fence);
    pthread_mutex_unlock(&inst->submit_mu);
    if (r == VK_ERROR_DEVICE_LOST) gfxhost__device_lost(inst, "vkQueueSubmit returned VK_ERROR_DEVICE_LOST");
    return r;
}
