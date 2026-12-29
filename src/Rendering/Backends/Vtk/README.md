# GeoPlatform VTK Renderer Backend

The full source build and the standalone App both compile the built-in VTK
renderer from this App directory.

## Host contract

The parent build must define `GeoPlatform::RendererBackendSDK` before adding this
directory. The SDK supplies the renderer-neutral interfaces and the DB/domain
contracts that a backend is allowed to consume.

This backend defines:

- `GeoPlatform::RendererBackendVtk`
- `GeoPlatform::Rendering::registerVtkRendererBackend()` as its unique
  composition entry point

`include/` exposes the native extension contracts for App-owned DBSyncs,
including abstract sync bases and factory registration. Concrete model,
print-bed and interaction syncs live in `App/src/Rendering/Vtk`.
`RenderThread`, Session implementation and document adapter remain private.
UI and interaction consumers continue to use renderer-neutral BaseRender APIs.
The App creates the VTK anti-aliasing preferences on the GUI thread before
opening views. Factory and DBSync registration also works before Qt is started.

## Graphics and frame protocol

Qt transfers an API-tagged graphics context through `GraphicsContextHandle`.
The current implementation accepts an owned shared OpenGL context, renders on
its private worker thread and publishes `PresentableFrame` values. Every
published non-zero `FrameId` must be returned through
`acknowledgeFrameAcquired()` before the corresponding buffer can be reused.

## Build integration

The App selects this provider by default. When configuring a custom App
provider list, include this directory alongside any enabled additional
providers in their factory registration order:

```cmake
-DGEOPLATFORM_APP_RENDERER_BACKEND_SOURCE_DIRS=<App>/src/Rendering/Backends/Vtk\;<external-provider>
```

The existing App dependency setup provides VTK and the required Qt components.
