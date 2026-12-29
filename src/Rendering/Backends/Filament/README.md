# RendererBackendFilament

App-owned Google Filament renderer backend for GeoPlatform. The full source host
and the standalone App compile this same provider when enabled. The SDK
supplies the renderer-neutral contract and shared environment images.

Current implementation consumes the Qt-owned transferred OpenGL context,
creates a Filament `Engine` in the same share group, renders to private
triple-buffered OpenGL textures, and publishes them through `PresentableFrame`.
`FilamentSceneAdapter` subscribes to `IDocumentReadView`, routes changes, and
owns each `IFilamentDBSync` lifecycle. Its public declaration and the generic
resource and factory contracts are in `include/`; private implementations
retain Engine, Session, thread and frame ownership. Concrete DB syncs,
environment policy and type/role registrations compile in
`App/src/Rendering/Filament`. Only that App module opts into native extension
headers in production; UI and interaction consumers retain renderer-neutral interfaces.
