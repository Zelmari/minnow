test('gpu-desktop',
  executable('test-gpu-desktop', 'desktop_test.cpp', libwayland_leak, keep_driver,
    dependencies: [test_desktop, gpu, gtest],
    cpp_args: '-DMINNOW_BUILT_GPU_MODULE="@0@"'.format(gpu_module.full_path()),
  ),
  depends: gpu_module,
  suite: 'integration',
  timeout: 180,
)
