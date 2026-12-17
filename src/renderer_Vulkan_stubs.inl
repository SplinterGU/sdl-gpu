// Operations the Vulkan renderer does not implement yet: they report an error and do nothing.

static GPU_bool SDLCALL vk_SetActiveTarget(GPU_Renderer* renderer, GPU_Target* target) { (void)renderer; (void)target; GPU_PushErrorCode("SetActiveTarget", GPU_ERROR_UNSUPPORTED_FUNCTION, "Not implemented by the Vulkan renderer yet."); return 0; }
static GPU_Target* SDLCALL vk_CreateAliasTarget(GPU_Renderer* renderer, GPU_Target* target) { (void)renderer; (void)target; GPU_PushErrorCode("CreateAliasTarget", GPU_ERROR_UNSUPPORTED_FUNCTION, "Not implemented by the Vulkan renderer yet."); return 0; }
static GPU_bool SDLCALL vk_AddDepthBuffer(GPU_Renderer* renderer, GPU_Target* target) { (void)renderer; (void)target; GPU_PushErrorCode("AddDepthBuffer", GPU_ERROR_UNSUPPORTED_FUNCTION, "Not implemented by the Vulkan renderer yet."); return 0; }
static void SDLCALL vk_SetAttributeSource(GPU_Renderer* renderer, int num_values, GPU_Attribute source) { (void)renderer; (void)num_values; (void)source; GPU_PushErrorCode("SetAttributeSource", GPU_ERROR_UNSUPPORTED_FUNCTION, "Not implemented by the Vulkan renderer yet."); }

static void vk_set_stubs(GPU_RendererImpl* impl)
{
    impl->SetActiveTarget = &vk_SetActiveTarget;
    impl->CreateAliasTarget = &vk_CreateAliasTarget;
    impl->AddDepthBuffer = &vk_AddDepthBuffer;
    impl->SetAttributeSource = &vk_SetAttributeSource;
}
