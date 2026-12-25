# These stand in for the module where no driver is needed.
fake_modules = []
foreach name, version : {'fake-gpu': meson.project_version(), 'old-gpu': '0.0.0'}
  fake_modules += shared_module(name, 'fake_module.cpp',
    name_prefix: '',
    dependencies: gpu,
    cpp_args: ['-fno-gnu-unique', '-DFAKE_VERSION="@0@"'.format(version)],
  )
endforeach
test('gpu-loader', executable('test-gpu-loader', 'loader_test.cpp',
    dependencies: [gpu, gtest],
    cpp_args: [
      '-DFAKE_MODULE="@0@"'.format(fake_modules[0].full_path()),
      '-DOLD_MODULE="@0@"'.format(fake_modules[1].full_path()),
    ],
  ),
  depends: fake_modules,
  suite: 'unit',
)
