package com.torusxo.trs;

import java.awt.BorderLayout;
import java.awt.Dimension;
import java.awt.EventQueue;
import java.io.File;
import java.io.IOException;
import java.awt.image.BufferedImage;
import java.nio.charset.StandardCharsets;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.time.Instant;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;

import javax.imageio.ImageIO;

import javax.swing.JComponent;
import javax.swing.JPanel;

import com.samskivert.swing.GroupLayout;

import com.threerings.config.ConfigReference;
import com.threerings.math.Box;
import com.threerings.opengl.geometry.config.GeometryConfig.AttributeArrayConfig;
import com.threerings.opengl.geometry.config.GeometryConfig.IndexedStored;
import com.threerings.opengl.geometry.config.GeometryConfig.SkinnedIndexedStored;
import com.threerings.opengl.material.config.MaterialConfig;
import com.threerings.opengl.model.Animation;
import com.threerings.opengl.model.Model;
import com.threerings.opengl.model.config.AnimationConfig;
import com.threerings.opengl.model.config.ArticulatedConfig;
import com.threerings.opengl.camera.OrbitCameraHandler;
import com.threerings.opengl.model.config.ModelConfig;
import com.threerings.opengl.model.config.StaticConfig;
import com.threerings.opengl.model.config.StaticSetConfig;
import com.threerings.opengl.model.tools.ModelViewer;

/**
 * Minimal SpiralView host used by ThreeRings Studio.
 *
 * The OpenGL AWT canvas still needs a native window, but that window contains only the canvas,
 * starts outside the desktop, and streams rendered frames into the Qt client. A small control file
 * lets the Qt model list replace the displayed model without restarting the JVM.
 */
public final class TrsModelPreview extends ModelViewer
{
  private static final class Request
  {
    final long id;
    final String model;
    final String clip;
    final long startedNanos;

    Request (long id, String model, String clip)
    {
      this.id = id;
      this.model = model;
      this.clip = clip;
      startedNanos = System.nanoTime();
    }
  }

  private static final class FrameMetrics
  {
    float coverage;
    float centerY;
  }

  public TrsModelPreview (String model, Path controlFile, Path statusFile, Path frameBase)
  {
    super(model);
    _controlFile = controlFile;
    _statusFile = statusFile;
    _frameBase = frameBase;

    _frame.setJMenuBar(null);
    _frame.setUndecorated(true);
    _frame.setType(java.awt.Window.Type.UTILITY);
    _frame.setAutoRequestFocus(false);
    _frame.setFocusableWindowState(false);
    _frame.setTitle("TRS Model Preview");
    _frame.setSize(800, 640);
    _frame.setLocation(-32000, -32000);
  }

  @Override
  protected JComponent createCanvasContainer ()
  {
    // ModelViewer's constructor still initializes its controls against this panel, but it is not
    // added to the frame. This leaves the renderer with a canvas-only client area.
    _cpanel = GroupLayout.makeVStretchBox(5);
    _canvas.setMinimumSize(new Dimension(1, 1));
    JPanel panel = new JPanel(new BorderLayout());
    panel.add(_canvas, BorderLayout.CENTER);
    return panel;
  }

  @Override
  protected void didInit ()
  {
    super.didInit();
    // The inherited 16 ms sleep is added after rendering and capture. Pace the
    // streamed animation frames ourselves to keep the total period near 16.7 ms.
    _sync60 = false;
    _showEnvironment.setSelected(false);
    ((ModelToolPrefs)_eprefs).updateEnvironment();
    _showGrid.setSelected(false);
    _showBounds.setSelected(false);
    _showCompass.setSelected(false);
    _showStats.setSelected(false);
    _grid.getColor().set(0.21F, 0.21F, 0.21F, 0.0F);
    _compositor.getDefaultBackgroundColor().set(0.20F, 0.20F, 0.20F, 0.0F);
    ((OrbitCameraHandler)_camhand).setCoordLimits(-1.5707964F, 1.5707964F, 0.25F, 100F);
    startControlWatcher();
    System.out.println("TRS_PREVIEW_READY: " + Instant.now() + " canvas-only background renderer");
  }

  @Override
  protected void willShutdown ()
  {
    _running = false;
    super.willShutdown();
  }

  private void startControlWatcher ()
  {
    if (_controlFile == null) {
      return;
    }
    Thread watcher = new Thread(() -> {
      while (_running) {
        try {
          if (Files.isRegularFile(_controlFile)) {
            List<String> lines = Files.readAllLines(_controlFile, StandardCharsets.UTF_8);
            if (lines.size() >= 2) {
              long id = Long.parseLong(lines.get(0).trim());
              String model = lines.get(1).trim();
              String clip = lines.size() > 2 ? lines.get(2).trim() : "";
              if (!model.isEmpty()) {
                offer(new Request(id, model, clip));
              }
            }
          }
          Thread.sleep(100L);
        } catch (InterruptedException e) {
          Thread.currentThread().interrupt();
          return;
        } catch (Exception e) {
          System.err.println("TRS_PREVIEW_CONTROL_ERROR: " + Instant.now() + " " + e);
        }
      }
    }, "trs-model-preview-control");
    watcher.setDaemon(true);
    watcher.start();
  }

  private synchronized void offer (Request request)
  {
    if (request.id <= _latestRequestId) {
      return;
    }
    _latestRequestId = request.id;
    _pending = request;
    if (!_drainScheduled) {
      _drainScheduled = true;
      EventQueue.invokeLater(this::drain);
    }
  }

  private void drain ()
  {
    Request request;
    synchronized (this) {
      request = _pending;
      _pending = null;
      if (request == null) {
        _drainScheduled = false;
        return;
      }
    }
    loadModel(request);
    synchronized (this) {
      if (_pending == null) {
        _drainScheduled = false;
      } else {
        EventQueue.invokeLater(this::drain);
      }
    }
  }

  private void loadModel (Request request)
  {
    _active = request;
    _fitPasses = 0;
    _fitPending = false;
    _lastVisibleDistance = 0F;
    _activeRendered = false;
    _clipAnimation = null;
    _framesSinceReport = 0;
    _lastFpsNanos = System.nanoTime();
    _firstRenderedMs = 0;
    _captureNanos = 0;
    _writeNanos = 0;
    _frame.setSize(request.clip.isEmpty() ? 800 : 480, request.clip.isEmpty() ? 640 : 384);
    _canvas.setVSyncEnabled(request.clip.isEmpty());
    publish(request, "LOADING", "Resolving model configuration");
    try {
      String resourcePath = _rsrcmgr.getResourcePath(new File(request.model));
      if (resourcePath == null) {
        _reportedRequestId = request.id;
        publish(request, "ERROR", "Model is outside the game resource directory");
        return;
      }
      ModelConfig.Derived impl = new ModelConfig.Derived();
      impl.model = new ConfigReference<ModelConfig>(resourcePath);
      ModelConfig config = new ModelConfig(impl);
      config.init(_cfgmgr);
      ModelConfig display = modelDisplay(config, request.clip.isEmpty());
      Model attachment = null;
      String attachmentBone = null;
      if (!request.clip.isEmpty() && !(config.getOriginal() instanceof ArticulatedConfig)) {
        ModelConfig knight = _cfgmgr.getConfig(ModelConfig.class, "character/pc/model.dat");
        if (knight == null || !(knight.getOriginal() instanceof ArticulatedConfig)) {
          throw new IllegalArgumentException("The original SK skeleton is unavailable for this model");
        }
        ArticulatedConfig skeleton = (ArticulatedConfig)knight.getOriginal().clone();
        skeleton.attachments = new ArticulatedConfig.Attachment[0];
        display = new ModelConfig(skeleton);
        display.init(_cfgmgr);
        attachment = new Model(this, config);
        String lower = resourcePath.toLowerCase(Locale.ROOT);
        attachmentBone = lower.contains("/helm/") ? "bone_helmet" :
          lower.contains("/shield/") ? "bone_shield" :
          lower.contains("/weapon/") || lower.contains("/sword/") || lower.contains("/gun/") ? "bone_weapon_r" : "Root";
      }
      ModelConfig previous = _model.getConfig();
      if (previous != null) {
        previous.removeListener(this);
      }
      // Articulated implementations can retain their posed nodes and attachment transforms
      // when reconfigured. Replace the scene model while keeping the live renderer.
      Model replacement = new Model(this, display);
      _model.removeObserver(this);
      _scene.remove(_model);
      _model = replacement;
      _model.addObserver(this);
      display.addListener(this);
      _scene.add(_model);
      _model.reset();
      if (attachment != null) {
        _model.attach(attachmentBone, attachment);
        System.out.println("TRS_PREVIEW_ATTACHMENT: " + Instant.now() + " id=" + request.id +
          " bone=" + attachmentBone + " model=" + resourcePath);
      }
      if (!request.clip.isEmpty()) {
        boolean mapped = request.clip.startsWith("mapped:");
        if (!mapped && (!request.clip.matches("[A-Za-z0-9_/-]+") || request.clip.contains(".."))) {
          throw new IllegalArgumentException("Invalid animation name: " + request.clip);
        }
        String clipPath = mapped ? request.clip.substring("mapped:".length()) : "character/pc/" + request.clip + ".dat";
        _model.stopAllAnimations();
        _clipAnimation = mapped ? _model.getAnimation(clipPath) :
          _model.createAnimation(new ConfigReference<AnimationConfig>(clipPath));
        if (_clipAnimation == null) {
          throw new IllegalArgumentException("Animation is unavailable for this model: " + clipPath);
        }
        System.out.println("TRS_PREVIEW_ANIMATION: " + Instant.now() + " id=" + request.id + " " + clipPath);
      }
      _fitPending = true;
      publish(request, "CONFIGURED", "Waiting for a rendered frame");
      System.out.println("TRS_PREVIEW_MODEL: " + Instant.now() + " id=" + request.id + " " + resourcePath);
    } catch (Exception | LinkageError e) {
      _reportedRequestId = request.id;
      publish(request, "ERROR", e.getClass().getSimpleName() + ": " + String.valueOf(e.getMessage()));
      e.printStackTrace(System.err);
    }
  }

  private ModelConfig modelDisplay (ModelConfig config, boolean standalone)
  {
    ModelConfig.Implementation original = config.getOriginal();
    if (original instanceof ArticulatedConfig assembly && assembly.attachments.length > 0 &&
        (assembly.skin == null || assembly.skin.visible.length == 0) &&
        Arrays.stream(assembly.animationMappings).anyMatch(mapping -> mapping.startAutomatically)) {
      // Hold the assembled pose during framing. A selected clip starts once the camera is ready.
      ArticulatedConfig copy = (ArticulatedConfig)assembly.clone();
      for (ArticulatedConfig.AnimationMapping mapping : copy.animationMappings) {
        mapping.startAutomatically = false;
      }
      ModelConfig display = new ModelConfig(copy);
      display.init(config.getConfigManager());
      return display;
    }
    if (!standalone) return config;
    ModelConfig.MeshSet meshes;
    String variant = null;
    boolean selectedDefault = false;
    if (original instanceof StaticConfig model) {
      meshes = model.meshes;
    } else if (original instanceof StaticSetConfig model) {
      if (model.meshes == null || model.meshes.isEmpty()) return config;
      selectedDefault = model.model == null || !model.meshes.containsKey(model.model);
      variant = selectedDefault ? model.meshes.firstKey() : model.model;
      meshes = model.meshes.get(variant);
    } else {
      return config;
    }
    boolean skinned = meshes != null && meshes.visible != null && Arrays.stream(meshes.visible)
      .anyMatch(mesh -> mesh != null && mesh.geometry instanceof SkinnedIndexedStored);
    if (!skinned && !selectedDefault) {
      return config;
    }

    // A standalone part has no bone matrices. Show its bind pose using the ordinary material pass.
    ModelConfig.Imported copy = (ModelConfig.Imported)original.clone();
    if (copy instanceof StaticSetConfig model) model.model = variant;
    if (!skinned) {
      ModelConfig display = new ModelConfig(copy);
      display.init(config.getConfigManager());
      return display;
    }
    ModelConfig.MeshSet displayMeshes = copy instanceof StaticConfig model ? model.meshes :
      ((StaticSetConfig)copy).meshes.get(((StaticSetConfig)copy).model);
    for (ModelConfig.VisibleMesh mesh : displayMeshes.visible) {
      if (mesh == null || !(mesh.geometry instanceof SkinnedIndexedStored skin)) continue;
      AttributeArrayConfig[] attributes = Arrays.stream(skin.vertexAttribArrays)
        .filter(array -> !"boneIndices".equals(array.name) && !"boneWeights".equals(array.name))
        .toArray(AttributeArrayConfig[]::new);
      mesh.geometry = new IndexedStored(skin.bounds, skin.mode, attributes, skin.texCoordArrays,
        skin.colorArray, skin.normalArray, skin.vertexArray, skin.start, skin.end, skin.indices);
    }
    for (ModelConfig.Imported.MaterialMapping mapping : copy.materialMappings) {
      if (mapping.material == null) continue;
      String name = mapping.material.getName();
      if (!name.startsWith("Model/Skinned/")) continue;
      String standaloneName = "Model/" + name.substring("Model/Skinned/".length());
      if (_cfgmgr.getConfig(MaterialConfig.class, standaloneName) == null) {
        standaloneName = name.contains("Masked") ? "Model/Two-Sided/Masked (Soft)" : "Model/Two-Sided/Opaque";
      }
      ConfigReference<MaterialConfig> material = new ConfigReference<>(standaloneName);
      material.getArguments().putAll(mapping.material.getArguments());
      mapping.material = material;
    }
    ModelConfig display = new ModelConfig(copy);
    display.init(config.getConfigManager());
    System.out.println("TRS_PREVIEW_BIND_POSE: drawing standalone skinned parts without an armature");
    return display;
  }

  @Override
  protected void updateView (float elapsed)
  {
    super.updateView(elapsed);
    if (_clipAnimation != null && !_clipAnimation.isPlaying() &&
        (_activeRendered || (_active != null && elapsedMs(_active) >= 2000L))) {
      _clipAnimation.start();
    }
    if (_fitPending) {
      _fitPending = false;
      fitModel(_model.getConfig());
    }
  }

  @Override
  protected void renderView ()
  {
    try {
      super.renderView();
      Request request = _active;
      if (request == null || request.id != _latestRequestId) {
        return;
      }
      if (_activeRendered) {
        long interval = request.clip.isEmpty() ? 200000000L : 16666667L;
        if (_frameBase != null && System.nanoTime() - _lastFrameNanos >= interval) {
          long captureStart = System.nanoTime();
          BufferedImage frame = createSnapshot();
          _captureNanos += System.nanoTime() - captureStart;
          saveFrame(request, frame);
        }
        return;
      }
      if (_reportedRequestId == request.id) {
        return;
      }
      if (_fitPending) return;
      _model.updateBounds();
      Box bounds = _model.getBounds();
      if (bounds != null && !bounds.isEmpty() && _canvas.getWidth() > 0 && _canvas.getHeight() > 0) {
        BufferedImage frame = createSnapshot();
        FrameMetrics metrics = measureFrame(frame);
        float coverage = metrics.coverage;
        OrbitCameraHandler camera = (OrbitCameraHandler)_camhand;
        if (coverage > 0F) {
          _lastVisibleDistance = camera.getCoords().distance;
          _lastVisibleTargetZ = camera.getTarget().z;
        } else if (_lastVisibleDistance > 0F) {
          // If tightening the framing clipped a thin or offset part, restore the last visible camera.
          camera.getCoords().distance = _lastVisibleDistance;
          camera.getTarget().z = _lastVisibleTargetZ;
          _lastVisibleDistance = 0F;
          _fitPasses = 3;
          return;
        }
        if (coverage > 0F && _fitPasses < 3 && (coverage < 0.42F || coverage > 0.75F)) {
          float oldDistance = camera.getCoords().distance;
          float newDistance = Math.max(0.35F, Math.min(100F, oldDistance * coverage / 0.58F));
          if (Math.abs(newDistance - oldDistance) > 0.02F) {
            camera.getCoords().distance = newDistance;
            _fitPasses++;
            System.out.println("TRS_PREVIEW_AUTOFRAME: " + Instant.now() + " id=" + request.id +
              " pass=" + _fitPasses + " coverage=" + coverage + " distance=" + newDistance);
            return;
          }
        }
        if (coverage > 0F && _fitPasses < 3 && Math.abs(metrics.centerY - 0.5F) > 0.05F) {
          float shift = (0.5F - metrics.centerY) * camera.getCoords().distance * 0.8F;
          camera.getTarget().z += shift;
          _fitPasses++;
          System.out.println("TRS_PREVIEW_AUTOFRAME: " + Instant.now() + " id=" + request.id +
            " pass=" + _fitPasses + " centerY=" + metrics.centerY + " targetZ=" + camera.getTarget().z);
          return;
        }
        if (coverage <= 0F) {
          if (elapsedMs(request) >= 15000L) {
            _reportedRequestId = request.id;
            publish(request, "EMPTY", "No distinguishable model pixels after 15 seconds");
          }
          return;
        }
        _reportedRequestId = request.id;
        _activeRendered = true;
        saveFrame(request, frame);
        publish(request, "RENDERED", "Visible frame rendered; coverage=" + coverage);
        String capture = System.getProperty("trs.preview.capture");
        if (capture != null && !capture.isEmpty()) {
          try {
            ImageIO.write(frame, "png", new File(capture + "-" + request.id + ".png"));
          } catch (IOException e) {
            System.err.println("TRS_PREVIEW_CAPTURE_ERROR: " + Instant.now() + " " + e);
          }
        }
      } else if (elapsedMs(request) >= 15000L) {
        _reportedRequestId = request.id;
        publish(request, "EMPTY", "No visible model bounds after 15 seconds");
      }
    } catch (RuntimeException | LinkageError e) {
      Request request = _active;
      if (request != null && _reportedRequestId != request.id) {
        _reportedRequestId = request.id;
        publish(request, "ERROR", "Render failed: " + e.getClass().getSimpleName());
      }
      throw e;
    }
  }

  private FrameMetrics measureFrame (BufferedImage frame)
  {
    FrameMetrics metrics = new FrameMetrics();
    int width = frame.getWidth(), height = frame.getHeight();
    int background = frame.getRGB(0, 0);
    int br = (background >> 16) & 255, bg = (background >> 8) & 255, bb = background & 255;
    int left = width, top = height, right = -1, bottom = -1, pixels = 0;
    for (int y = 0; y < height; y += 2) {
      for (int x = 0; x < width; x += 2) {
        int color = frame.getRGB(x, y);
        int difference = Math.abs(((color >> 16) & 255) - br) +
          Math.abs(((color >> 8) & 255) - bg) + Math.abs((color & 255) - bb);
        if (difference < 42) {
          continue;
        }
        pixels++;
        left = Math.min(left, x); right = Math.max(right, x);
        top = Math.min(top, y); bottom = Math.max(bottom, y);
      }
    }
    if (pixels < 20) {
      return metrics;
    }
    metrics.coverage = Math.max((right - left + 1F) / width, (bottom - top + 1F) / height);
    metrics.centerY = (top + bottom + 1F) / (2F * height);
    return metrics;
  }

  private void fitModel (ModelConfig display)
  {
    if (_model == null) {
      return;
    }
    _model.updateBounds();
    Box bounds = _model.getBounds();
    // Sound emitters and other attachments can enlarge the scene bounds far beyond the visible skin.
    if (display.getOriginal() instanceof ArticulatedConfig articulated &&
        articulated.skin != null && articulated.skin.bounds != null && !articulated.skin.bounds.isEmpty()) {
      Box skin = articulated.skin.bounds;
      float skinSize = skin.getLongestEdge();
      if (skinSize > 0F && Float.isFinite(skinSize) &&
          (bounds == null || bounds.isEmpty() || bounds.getLongestEdge() > 5F * skinSize)) {
        bounds = skin;
        System.out.println("TRS_PREVIEW_FIT_SKIN: using visible skin instead of attachment bounds");
      }
    }
    if (bounds == null || bounds.isEmpty()) {
      return;
    }
    OrbitCameraHandler camera = (OrbitCameraHandler)_camhand;
    camera.getTarget().set(bounds.getCenter());
    float longest = Math.max(0.1F, bounds.getLongestEdge());
    float aspect = Math.max(0.25F, (float)_canvas.getWidth() / Math.max(1, _canvas.getHeight()));
    camera.getCoords().distance = Math.max(2F, Math.min(50F,
      longest * (aspect < 1F ? 2.4F / aspect : 2.4F)));
    System.out.println("TRS_PREVIEW_FIT: " + Instant.now() + " bounds=" + bounds +
      " longest=" + longest + " distance=" + camera.getCoords().distance);
  }

  private static long elapsedMs (Request request)
  {
    return (System.nanoTime() - request.startedNanos) / 1000000L;
  }

  private void saveFrame (Request request, BufferedImage frame)
  {
    if (_frameBase == null) {
      return;
    }
    writeFrame(request, frame);
  }

  private void writeFrame (Request request, BufferedImage frame)
  {
    boolean animation = !request.clip.isEmpty();
    Path destination = Path.of(_frameBase + "-" + request.id + (animation ? ".raw" : ".png"));
    Path temporary = destination.resolveSibling(destination.getFileName() + ".tmp");
    long writeStart = System.nanoTime();
    try {
      if (animation) {
        int width = frame.getWidth(), height = frame.getHeight();
        int[] pixels = frame.getRGB(0, 0, width, height, null, 0, width);
        ByteBuffer buffer = ByteBuffer.allocate(12 + pixels.length * 4).order(ByteOrder.LITTLE_ENDIAN);
        buffer.put((byte)'T').put((byte)'R').put((byte)'S').put((byte)'4');
        buffer.putInt(width).putInt(height);
        for (int pixel : pixels) buffer.putInt(pixel);
        Files.write(temporary, buffer.array());
      } else {
        ImageIO.write(frame, "png", temporary.toFile());
      }
      replaceFile(temporary, destination);
      _writeNanos += System.nanoTime() - writeStart;
      _lastFrameNanos = System.nanoTime();
      if (animation && ++_framesSinceReport >= 120) {
        long now = System.nanoTime();
        double fps = _lastFpsNanos == 0 ? 0 : _framesSinceReport * 1e9 / (now - _lastFpsNanos);
        System.out.println("TRS_PREVIEW_FPS: " + Instant.now() + " id=" + request.id + " fps=" + fps +
          " captureMs=" + (_captureNanos / 120000000.0) + " writeMs=" + (_writeNanos / 120000000.0));
        publish(request, "RENDERED", String.format(Locale.ROOT, "%.1f fps streamed (60 fps target)", fps));
        _lastFpsNanos = now;
        _framesSinceReport = 0;
        _captureNanos = 0;
        _writeNanos = 0;
      }
    } catch (IOException e) {
      System.err.println("TRS_PREVIEW_FRAME_ERROR: " + Instant.now() + " id=" + request.id + " " + e);
    }
  }

  private static void replaceFile (Path temporary, Path destination)
    throws IOException
  {
    IOException failure = null;
    for (int attempt = 0; attempt < 20; attempt++) {
      try {
        try {
          Files.move(temporary, destination, StandardCopyOption.ATOMIC_MOVE,
            StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) {
          Files.move(temporary, destination, StandardCopyOption.REPLACE_EXISTING);
        }
        return;
      } catch (IOException e) {
        failure = e;
        try {
          Thread.sleep(10L);
        } catch (InterruptedException interrupted) {
          Thread.currentThread().interrupt();
          break;
        }
      }
    }
    throw failure;
  }

  private void publish (Request request, String state, String detail)
  {
    long elapsed = elapsedMs(request);
    if ("RENDERED".equals(state)) {
      if (_firstRenderedMs == 0) _firstRenderedMs = elapsed;
      elapsed = _firstRenderedMs;
    }
    String message = detail.replace('\r', ' ').replace('\n', ' ');
    System.out.println("TRS_PREVIEW_STATE: " + Instant.now() + " id=" + request.id +
      " state=" + state + " elapsedMs=" + elapsed + " " + message);
    System.out.flush();
    if (_statusFile == null) {
      return;
    }
    Path temporary = _statusFile.resolveSibling(_statusFile.getFileName() + ".tmp");
    try {
      Files.writeString(temporary, request.id + "\n" + state + "\n" + elapsed + "\n" + message,
        StandardCharsets.UTF_8);
      replaceFile(temporary, _statusFile);
    } catch (IOException e) {
      System.err.println("TRS_PREVIEW_STATUS_ERROR: " + Instant.now() + " " + e);
    }
  }

  public static void main (String[] args)
  {
    if (args.length < 1) {
      throw new IllegalArgumentException("Expected model path and control/status/frame file paths");
    }
    Path control = args.length > 1 ? Path.of(args[1]) : null;
    Path status = args.length > 2 ? Path.of(args[2]) : null;
    Path frameBase = args.length > 3 ? Path.of(args[3]) : null;
    new TrsModelPreview(args[0], control, status, frameBase).startup();
  }

  private final Path _controlFile;
  private final Path _statusFile;
  private final Path _frameBase;
  private volatile boolean _running = true;
  private volatile long _latestRequestId;
  private Request _pending;
  private boolean _drainScheduled;
  private Request _active;
  private long _reportedRequestId;
  private int _fitPasses;
  private boolean _fitPending;
  private float _lastVisibleDistance;
  private float _lastVisibleTargetZ;
  private boolean _activeRendered;
  private long _lastFrameNanos;
  private Animation _clipAnimation;
  private long _lastFpsNanos;
  private int _framesSinceReport;
  private long _captureNanos;
  private long _writeNanos;
  private volatile long _firstRenderedMs;
}
