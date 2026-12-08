%% Select the GPU backend used by objects created afterwards.
% The name is "opengl" or "vulkan", case-insensitive. Objects that already
% exist keep their backend. If the backend is not available, creating the
% next shading pipeline or calculator raises an error. The default is
% "opengl", or the value of the environment variable VAT_GPU_BACKEND.
function setBackend(backend)
    arguments
        backend (1, 1) string
    end
    name = lower(string(validatestring(backend, ["opengl", "vulkan"])));
    MexGateway("none.setBackend", name);
end
