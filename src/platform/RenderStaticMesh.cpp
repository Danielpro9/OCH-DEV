#include "platform/RenderAPI.h"

void renderStaticMeshCreate(RenderStaticMesh& mesh)
{
    renderStaticMeshDestroy(mesh);
#if PLATFORM_PERSISTENT_RENDER_MESH
    mesh.persistentHandle = renderCreatePersistentMesh();
#endif
}

void renderStaticMeshDestroy(RenderStaticMesh& mesh)
{
#if PLATFORM_PERSISTENT_RENDER_MESH
    if (mesh.persistentHandle > 0)
        renderDestroyPersistentMesh(mesh.persistentHandle);
#endif
    mesh.persistentHandle = 0;
    mesh.persistentReady = false;
#ifdef DSI_PLATFORM
    // A fresh mesh rather than clear(), which keeps every vector's storage: a
    // section renderer moved to another position or gone dormant
    // (WorldRenderer::setDontDraw()) kept its whole compiled GX list until
    // its next build published, out of sight of the heap's free space -- 14
    // of 50 renderers holding 160 KB with nothing in them at the end of a
    // 5-minute emulator flight.
    mesh.captured = RenderCapturedMesh();
#else
    mesh.captured.clear();
#endif
}

bool renderStaticMeshCompile(RenderStaticMesh& mesh, const RenderInterleavedMesh& source)
{
    mesh.persistentReady = false;
    mesh.captured.clear();

#if PLATFORM_PERSISTENT_RENDER_MESH
    if (mesh.persistentHandle > 0 && renderCompilePersistentMesh(mesh.persistentHandle, source))
    {
        mesh.persistentReady = true;
        return true;
    }
#endif

    return renderCaptureInterleaved(source, mesh.captured, false);
}

bool renderStaticMeshDraw(const RenderStaticMesh& mesh)
{
#if PLATFORM_PERSISTENT_RENDER_MESH
    if (mesh.persistentReady && renderDrawPersistentMesh(mesh.persistentHandle))
        return true;
#endif
    return renderDrawCaptured(mesh.captured);
}
