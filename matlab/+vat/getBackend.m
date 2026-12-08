%% Return the GPU backend that new objects will use, "opengl" or "vulkan".
function backend = getBackend()
    backend = string(MexGateway("none.getBackend"));
end
