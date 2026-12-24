/* SwitchRecomp: the FSR 3 upscaler's passes (fsr3.c), driven by dlss.c at the scene point */
#pragma once
#include "nx/gpu/vk/vk.h"
typedef struct {
    VkImageView color, depth, mv; /* the scene, its depth (0 near, 1 far) and render-size motion vectors, all in GENERAL */
    float jitter[2];              /* the frame's jitter: where the picture moved, render pixels */
    float p00, p11, znear, zfar;  /* the camera's projection */
    float sharp;                  /* RCAS, 0 = off, 1 = most */
    int reset;
} Fsr3In;
int vk_fsr3_setup(void); /* its pipelines; 0 = this GPU can't */
int vk_fsr3_prepare(u32 w, u32 h, u32 ow, u32 oh, VkFormat scene); /* pipelines and images; 0 = this GPU can't */
u32 vk_fsr3_phases(float ratio);                                   /* the jitter's length for that output / render size */
VkImage vk_fsr3_run(VkCommandBuffer cb, const Fsr3In* in, VkFormat* fmt); /* its result, in GENERAL */
