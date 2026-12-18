# SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.


if get_option('or_runtime')
  # The runtime ABI conformance suite has no OPK runtime dependencies.
  or_host_conformance_tests = executable(
    'or_host_conformance_tests',
    [
      '../third-party/optimized-runtimes/interfaces/or/conformance/host_conformance_test.cpp',
      '../third-party/optimized-runtimes/interfaces/or/conformance/mock_runtime.cpp',
    ],
    dependencies : [gtest_main_dep, gtest_dep],
  )
  test('or_host_conformance_tests', or_host_conformance_tests, timeout : 60)
  test(
    'or_host_conformance_rejects_wrong_output',
    or_host_conformance_tests,
    args : ['--gtest_filter=HostConformance.RepeatedHostExecution'],
    env : ['OR_MOCK_FAULT=wrong-output'],
    should_fail : true,
    timeout : 60,
  )
  test(
    'or_host_conformance_rejects_bootstrap_write',
    or_host_conformance_tests,
    args : ['--gtest_filter=HostConformance.BootstrapVersionMismatchPreservesTable'],
    env : ['OR_MOCK_FAULT=clobber-bootstrap'],
    should_fail : true,
    timeout : 60,
  )
endif

jsoncons_dep = dependency(
  'jsoncons',
  required : true,
  fallback : ['jsoncons', 'jsoncons_dep'],
)

pipeline_preset_tests = executable(
  'pipeline_preset_tests',
  ['pipeline_preset_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, fmt_dep, magic_enum_dep, tl_expected_dep],
  link_with : [common],
)

config_schema_resources_tests = executable(
  'config_schema_resources_tests',
  ['config_schema_resources_test.cpp'],
  cpp_args : [
    '-DOPK_REPOSITORY_ROOT="@0@"'.format(opk_repository_root),
  ],
  dependencies : [gtest_main_dep, gtest_dep, jsoncons_dep],
)

config_validator_tests = executable(
  'config_validator_tests',
  [
    'config_validator_model_v2_test.cpp',
    'config_validator_opchain_v3_test.cpp',
    '../config-validator/RepositoryValidator.cpp',
    'config_validator_repository_test.cpp',
    'config_validator_report_test.cpp',
    'config_validator_test.cpp',
  ],
  cpp_args : [
    '-DOPK_REPOSITORY_ROOT="@0@"'.format(opk_repository_root),
  ],
  dependencies : [gtest_main_dep, gtest_dep, config_validator_dep, jsoncons_dep],
)

model_descriptor_tests = executable(
  'model_descriptor_tests',
  ['model_descriptor_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

base64_tests = executable(
  'base64_tests',
  ['base64_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep],
  link_with : [common],
)

surface_painter_tests = executable(
  'surface_painter_tests',
  ['surface_painter_test.cpp', '../elements/opkosd/DebugOverlayRenderer.cpp'],
  include_directories : [common_include, include_directories('../elements/opkosd')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

metadata_text_display_tests = executable(
  'metadata_text_display_tests',
  ['metadata_text_display_test.cpp', '../examples/common/TextDisplay.cpp'],
  include_directories : [common_include, include_directories('../examples/common')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('metadata_text_display_tests', metadata_text_display_tests)

voice_conversation_tests = executable(
  'voice_conversation_tests', ['voice_conversation_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, open_perception_kit_dep],
)
test('voice_conversation_tests', voice_conversation_tests)

gst_meta_wrapper_tests = executable(
  'gst_meta_wrapper_tests',
  ['gst_meta_wrapper_test.cpp'],
  include_directories : [common_include],

  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

frame_results_packet_tests = executable(
  'frame_results_packet_tests',
  ['frame_results_packet_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('frame_results_packet_tests', frame_results_packet_tests, timeout : 30)

pipeline_input_tests = executable(
  'pipeline_input_tests', ['pipeline_input_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps, pipeline_input_dep],
)
test('pipeline_input_tests', pipeline_input_tests, timeout : 30)

opkinfer_input_request_tests = executable(
  'opkinfer_input_request_tests', ['opkinfer_input_request_test.cpp'],
  cpp_args : ['-DOPKINFER_PLUGIN_PATH="' + gstopkinfer.full_path() + '"'],
  dependencies : [gtest_main_dep, gtest_dep, gst_dep],
)
test('opkinfer_input_request_tests', opkinfer_input_request_tests,
     depends : [gstopkinfer], env : ['G_DEBUG=fatal-criticals'], timeout : 30)

opkcomm_serialize_results_tests = executable(
  'opkcomm_serialize_results_tests',
  ['opkcomm_serialize_results_test.cpp', '../elements/opkcomm/writer.cpp'],
  include_directories : [common_include, include_directories('../elements/opkcomm')],
  cpp_args : ['-DOPKCOMM_PLUGIN_PATH="' + opkcomm.full_path() + '"'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test(
  'opkcomm_serialize_results_tests', opkcomm_serialize_results_tests,
  depends : [opkcomm], env : ['G_DEBUG=fatal-criticals'], timeout : 30,
)

gst_video_buffer_tests = executable(
  'gst_video_buffer_tests',
  ['gst_video_buffer_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

model_manager_tests = executable(
  'model_manager_tests',
  [
    'model_manager_test.cpp',
    '../elements/opksink/model.cpp',
    '../elements/opksink/model_group.cpp',
    '../elements/opksink/model_manager.cpp',
  ],
  include_directories : [common_include, include_directories('../elements/opksink')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

opchain_descriptor_tests = executable(
  'opchain_descriptor_tests',
  ['opchain_descriptor_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

opk_menu_discover_tests = executable(
  'opk_menu_discover_tests',
  ['opk_menu_discover_test.cpp', '../opk-menu/discover.cpp'],
  include_directories : [common_include, include_directories('../opk-menu')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

if mlwl_enabled
  mlwl_tensor_tests = executable(
    'mlwl_tensor_tests',
    ['mlwl_tensor_test.cpp', '../ops-mlwl/TensorLayout.cpp'],
    include_directories : [common_include, include_directories('../ops-mlwl')],
    dependencies : [gtest_main_dep, opk_deps, mlwl_dep, mlwl_vulkan_dep],
    override_options : ['b_ndebug=true'],
  )
  test('mlwl_tensor_tests', mlwl_tensor_tests)
endif

if python_ops_enabled
  python_script_op_tests = executable(
    'python_script_op_tests',
    ['python_script_op_test.cpp', '../ops-python/Plugin.cpp'],
    include_directories : [common_include, include_directories('../ops-python')],
    cpp_args : [
      '-DPYTHON_SCRIPT_OP_FIXTURES="' + meson.current_source_dir() / 'python_script_op' + '"',
    ],
    dependencies : [gtest_main_dep, gtest_dep, python_ops_test_dep],
  )
  python_runtime_attachment_test_module = shared_module(
    'opk_python_runtime_attachment_test',
    ['python_runtime_attachment_test_module.cpp'],
    include_directories : [common_include, include_directories('../ops-python')],
    cpp_args : [
      '-DPYTHON_SCRIPT_OP_FIXTURES="' + meson.current_source_dir() / 'python_script_op' + '"',
    ],
    dependencies : [python_ops_test_dep],
    name_prefix : '',
  )
  byom_blazeface_example_test_env = environment()
  byom_blazeface_example_test_env.prepend(
    'PYTHONPATH',
    meson.project_source_root() / '../generated/open_perception_kit/python/src',
  )
  test(
    'byom_blazeface_example_tests',
    test_python,
    args : [files('byom_blazeface_example_test.py')],
    env : byom_blazeface_example_test_env,
  )
  python_script_pipeline_test_env = environment()
  python_script_pipeline_test_env.prepend(
    'PYTHONPATH',
    meson.project_source_root() / '../generated/open_perception_kit/python/src',
  )
  python_script_pipeline_test_env.prepend('PYTHONPATH', meson.project_source_root() / 'ops-python')
  test(
    'image_geometry_pipeline_tests',
    test_python,
    args : [files('image_geometry_pipeline_test.py'), meson.project_build_root() / 'meson-out'],
    env : python_script_pipeline_test_env,
    depends : [gstopkinfer, gstopktracker, gstopkosd, opkcomm, onnxops, stdops, python_ops],
    timeout : 90,
    is_parallel : false,
  )
  test(
    'gaze_pipeline_tests',
    test_python,
    args : [files('gaze_pipeline_test.py'), meson.project_build_root() / 'meson-out'],
    env : python_script_pipeline_test_env,
    depends : [gstopkinfer, gstopkosd, opkcomm, onnxops, stdops, python_ops],
    timeout : 90,
    is_parallel : false,
  )
  test(
    'python_script_pipeline_tests',
    test_python,
    args : [
      files('python_script_pipeline_test.py'),
      meson.project_source_root() / '..',
      meson.project_build_root() / 'meson-out',
    ],
    env : python_script_pipeline_test_env,
    depends : [gstopkinfer, opkcomm, onnxops, stdops, python_ops],
    timeout : 90,
    is_parallel : false,
  )
endif

# Test-only OpChain plugin for scheduling and artifact-free image stages.
qos_delay_op = shared_module(
  'opk-test-qos-delay',
  ['qos_delay_op.cpp'],
  include_directories : [common_include],
  dependencies : [opk_deps],
  link_with : [common],
  name_prefix : '',
  gnu_symbol_visibility : 'default',
  install : false,
)

output_capability_tests = executable(
  'output_capability_tests',
  ['output_capability_test.cpp'],
  include_directories : [common_include],
  cpp_args : ['-DOPK_STDOPS_PATH="' + stdops.full_path() + '"',
              '-DOPK_DELAY_PATH="' + qos_delay_op.full_path() + '"'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

image_feedback_reset_tests = executable(
  'image_feedback_reset_tests', ['image_feedback_reset_test.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args : ['-DOPK_REPOSITORY_ROOT="' + opk_repository_root + '"',
              '-DOPK_STDOPS_PATH="' + stdops.full_path() + '"',
              '-DOPK_ONNXOPS_PATH="' + onnxops.full_path() + '"',
              '-DOPK_DELAY_PATH="' + qos_delay_op.full_path() + '"'] +
              (python_ops_enabled ? ['-DOPK_PYTHONOPS_PATH="' + python_ops.full_path() + '"'] : []),
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('image_feedback_reset_tests', image_feedback_reset_tests,
     depends : [stdops, onnxops, qos_delay_op] + (python_ops_enabled ? [python_ops] : []))

matrix_operations_tests = executable(
  'matrix_operations_tests',
  ['matrix_operations_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep],
)

kalman_filter_tests = executable(
  'kalman_filter_tests',
  ['kalman_filter_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep],
)

hungarian_tests = executable(
  'hungarian_tests',
  ['hungarian_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep],
)

iou_tests = executable(
  'iou_tests',
  ['iou_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep],
)

yolo_parser_tests = executable(
  'yolo_parser_tests',
  ['yolo_parser_test.cpp', '../ops-std/postproc/YoloParser.cpp', '../ops-std/postproc/YoloXParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args: ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

image_geometry_tests = executable(
  'image_geometry_tests',
  ['image_geometry_test.cpp', '../ops-std/InferenceControllerOp.cpp',
   '../ops-std/postproc/UltrafaceParser.cpp', '../ops-std/postproc/ScrfdParser.cpp',
   '../elements/opktracker/FrameInputs.cpp'],
  include_directories : [common_include, include_directories('../ops-std'), include_directories('../elements/opktracker')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('image_geometry_tests', image_geometry_tests)

classification_results_tests = executable(
  'classification_results_tests',
  ['classification_results_test.cpp', '../ops-std/postproc/CameraContactParser.cpp',
   '../ops-std/postproc/PersonClassificationParser.cpp', '../ops-std/postproc/ImageNetClassificationParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('classification_results_tests', classification_results_tests)

yolo26_instance_segmentation_parser_tests = executable(
  'yolo26_instance_segmentation_parser_tests',
  [
    'yolo26_instance_segmentation_parser_test.cpp',
    '../ops-std/postproc/Yolo26InstanceSegmentationParser.cpp',
  ],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args : ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

yolo26_semantic_segmentation_parser_tests = executable(
  'yolo26_semantic_segmentation_parser_tests',
  [
    'yolo26_semantic_segmentation_parser_test.cpp',
    '../ops-std/postproc/Yolo26SemanticSegmentationParser.cpp',
  ],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args : ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

rvm_parser_tests = executable(
  'rvm_parser_tests',
  ['rvm_parser_test.cpp', '../ops-std/postproc/RvmParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args: ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

retinaface_parser_tests = executable(
  'retinaface_parser_tests',
  ['retinaface_parser_test.cpp', '../ops-std/postproc/RetinaFaceParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args: ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
bgr_image_preprocess_tests = executable(
  'bgr_image_preprocess_tests',
  ['bgr_image_preprocess_test.cpp', '../ops-std/preproc/GenericImageTensorBuilder.cpp',
   '../ops-std/preproc/CpuImageKernels.cpp', '../ops-std/preproc/CpuImageKernelsI420.cpp',
   '../ops-std/preproc/CpuImageKernelsNv12.cpp', '../ops-std/preproc/CpuImageKernelsYuy2.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args: ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('retinaface_parser_tests', retinaface_parser_tests)
test('bgr_image_preprocess_tests', bgr_image_preprocess_tests)

mask_metadata_tests = executable(
  'mask_metadata_tests',
  ['mask_metadata_test.cpp', '../ops-std/postproc/ModNetSegmentationParser.cpp', '../ops-std/postproc/PaddleocrParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args : ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('mask_metadata_tests', mask_metadata_tests)

gaze_detection_parser_tests = executable(
  'gaze_detection_parser_tests',
  ['gaze_detection_parser_test.cpp', '../ops-std/postproc/GazeDetectionParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args: ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

onnx_tensor_tests = executable(
  'onnx_tensor_tests',
  ['onnx_tensor_test.cpp'],
  include_directories : [common_include, include_directories('../ops-onnx')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps, onnx_dep],
  link_with : [common],
)

logging_tests = executable(
  'logging_tests',
  ['LoggingTest.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, fmt_dep],
  link_with : [common],
)

logger_tests = executable(
  'logger_tests',
  ['LoggerTest.cpp'],
  include_directories : [common_include, logging_internal_include],
  dependencies : [gtest_main_dep, gtest_dep, fmt_dep, threads_dep],
  link_with : [logging],
)

logging_environment_probe = executable(
  'logging_environment_probe',
  ['LoggingEnvironmentProbe.cpp'],
  include_directories : [common_include],
  dependencies : [fmt_dep],
  link_with : [common],
)

performance_metrics_tests = executable(
  'performance_metrics_tests',
  ['performance_metrics_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

opktracker_matching_tests = executable(
  'opktracker_matching_tests',
  ['opktracker_matching_test.cpp',
   'embedding_contract_test.cpp',
   'tracking_contract_test.cpp',
   '../ops-std/postproc/ObjectEmbeddingParser.cpp',
   '../elements/opktracker/FrameInputs.cpp',
   '../elements/opktracker/Tracker.cpp',
   '../elements/opktracker/TrackingOutput.cpp',
   '../elements/opktracker/Matching.cpp',
   '../elements/opktracker/TrackLifecycle.cpp',
   '../elements/opktracker/TrackState.cpp',
   ],
  include_directories : [common_include, include_directories('../elements/opktracker'), include_directories('../ops-std')],
  cpp_args: ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

opktracker_tracking_output_tests = executable(
  'opktracker_tracking_output_tests',
  ['opktracker_tracking_output_test.cpp',
   '../elements/opktracker/TrackingOutput.cpp'],
  include_directories : [common_include, include_directories('../elements/opktracker')],
  cpp_args: ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

webrtc_session_tests = executable(
  'webrtc_session_tests',
  ['webrtc_session_test.cpp',
   '../elements/opksink/webrtc_session.cpp',
   '../elements/opksink/utils.cpp'],
  include_directories : [common_include, include_directories('../elements/opksink')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

runtime_pipeline_tests = executable(
  'runtime_pipeline_tests',
  ['runtime_pipeline_test.cpp'],
  include_directories : [common_include, include_directories('..')],
  cpp_args : ['-DOPK_PERFORMANCE_PLUGIN_PATH="' + gstopkperformance.full_path() + '"'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [opk_runtime, common],
)

image_preprocess_role_env = environment()
image_preprocess_role_env.prepend('LD_LIBRARY_PATH', fs.parent(stdops.full_path()))
image_preprocess_role_args = []
image_preprocess_role_dependencies = [stdops]
if gpu_enabled
  image_preprocess_role_env.prepend('LD_LIBRARY_PATH', fs.parent(gpuops.full_path()))
  image_preprocess_role_args += ['-DOPK_GPU_OPS']
  image_preprocess_role_dependencies += [gpuops]
endif

paddle_ocr_preprocess_tests = executable(
  'paddle_ocr_preprocess_tests',
  ['paddle_ocr_preprocess_test.cpp', '../ops-std/PaddleOcrPreprocessOp.cpp',
   '../ops-std/InferenceControllerOp.cpp', '../ops-std/postproc/PaddleOcrDbDetectionParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
  cpp_args : image_preprocess_role_args,
)

paddle_ocr_parser_tests = executable(
  'paddle_ocr_parser_tests',
  [
    'paddle_ocr_parser_test.cpp',
    '../ops-std/postproc/PaddleOcrDbDetectionParser.cpp',
    '../ops-std/postproc/PaddleOcrRecognitionParser.cpp',
  ],
  include_directories : [common_include, include_directories('../ops-std')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)

image_conversion_oracle_test = executable(
  'image_conversion_oracle_test',
  [
    'image_conversion_oracle_test.cpp',
    '../ops-std/preproc/CpuImageKernels.cpp',
    '../ops-std/preproc/CpuImageKernelsI420.cpp',
    '../ops-std/preproc/CpuImageKernelsNv12.cpp',
    '../ops-std/preproc/CpuImageKernelsYuy2.cpp',
  ],
  include_directories : [common_include, include_directories('../ops-std')],
)

python = test_python
gst_python = import('python').find_installation(python.full_path(), modules : ['gi'])
perception_python_sdk_path = meson.project_source_root() / '../generated/open_perception_kit/python/src'
python_guest_script_test_env = environment()
python_guest_script_test_env.prepend('PYTHONPATH', perception_python_sdk_path)
python_guest_script_executor = executable(
  'python_guest_script_executor',
  ['python_guest_script_executor.cpp'],
  cpp_args : [
    '-DPERCEPTION_PYTHON_EXECUTABLE="' + opk_python.full_path() + '"',
    '-DPERCEPTION_PYTHON_SDK_PATH="' + perception_python_sdk_path + '"',
  ],
  dependencies : [open_perception_kit_python_bridge_dep],
  install : false,
)

node = find_program('node', required : false)
npm = find_program('npm', required : false)
opksink_web = find_program(meson.project_source_root() / '../scripts/opksink-web.sh')

test('pipeline_preset_tests', pipeline_preset_tests)
test('config_schema_resources_tests', config_schema_resources_tests)
test('config_validator_tests', config_validator_tests)
test(
  'opk_config_check_cli_tests',
  python,
  args : [
    files('opk_config_check_cli_test.py'),
    opk_config_check.full_path(),
    opk_repository_root,
  ],
  depends : opk_config_check,
)
test('opchain_descriptor_tests', opchain_descriptor_tests)
test('opk_menu_discover_tests', opk_menu_discover_tests)
test('output_capability_tests', output_capability_tests, depends : [stdops, qos_delay_op])
if python_ops_enabled
  test('python_script_op_tests', python_script_op_tests)
  test(
    'python_runtime_attachment_tests',
    opk_python,
    args : [
      files('python_runtime_attachment_test.py'),
      python_runtime_attachment_test_module.full_path(),
    ],
    depends : python_runtime_attachment_test_module,
  )
endif
test(
  'opk_menu_cli_tests',
  python,
  args : [files('opk_menu_cli_test.py'), opk_menu.full_path()],
  depends : opk_menu,
  is_parallel : false,
)
test(
  'model_artifact_build_tests',
  python,
  args : [files('model_artifact_build_test.py')],
  timeout : 120,
)
test(
  'build_script_tests',
  python,
  args : [files('build_script_test.py'), opk_repository_root],
  timeout : 60,
)
test(
  'platform_init_script_tests',
  python,
  args : [files('platform_init_script_test.py'), opk_repository_root],
  timeout : 60,
)
test(
  'clang_tidy_report_tests',
  python,
  args : [files('clang_tidy_report_test.py')],
  timeout : 120,
)
test(
  'setup_lxc_dev_script_tests',
  python,
  args : [files('setup_lxc_dev_script_test.py'), opk_repository_root],
)
test(
  'content_dependency_pipeline_tests',
  gst_python,
  args : [
    files('content_dependency_pipeline_test.py'),
    qos_delay_op.full_path(),
    stdops.full_path(),
    gstopkinfer.full_path(),
    opkinferpre.full_path(),
  ],
  depends : [gstopkinfer, qos_delay_op, stdops, opkinferpre],
)
adaptive_inference_tests = executable(
  'adaptive_inference_tests',
  'adaptive_inference_test.cpp',
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, gst_dep],
)
test('adaptive_inference_tests', adaptive_inference_tests)
qos_pipeline_dependencies = [
  qos_delay_op,
  gstopkinfer,
  gstopktracker,
  gstopkperformance,
  gstopkosd,
  opkinferpre,
]
qos_pipeline_arguments = [files('qos_pipeline_test.py')]
foreach plugin : qos_pipeline_dependencies
  qos_pipeline_arguments += [plugin.full_path()]
endforeach
test(
  'qos_pipeline_tests',
  gst_python,
  args : qos_pipeline_arguments,
  depends : qos_pipeline_dependencies,
  timeout : 45,
)
benchmark(
  'adaptive_inference_comparison',
  gst_python,
  args : qos_pipeline_arguments + ['--compare'],
  depends : qos_pipeline_dependencies,
  timeout : 120,
)
test(
  'element_properties_tests',
  gst_python,
  args : [
    files('element_properties_test.py'),
    qos_delay_op.full_path(),
    gstopkinfer.full_path(),
    gstopktracker.full_path(),
    gstopkosd.full_path(),
    gstopkperformance.full_path(),
    opkcomm.full_path(),
    opkinferpre.full_path(),
    opksrc.full_path(),
  ],
  depends : [qos_delay_op, gstopkinfer, gstopktracker, gstopkosd,
              gstopkperformance, opkcomm, opkinferpre, opksrc],
)
test(
  'benchmark_inference_region_tests',
  gst_python,
  args : [files('benchmark_inference_region_test.py'), qos_delay_op.full_path(), gstopkinfer.full_path(),
          gstopkperformance.full_path(), opkcomm.full_path()],
  env : python_guest_script_test_env,
  depends : [qos_delay_op, gstopkinfer, gstopkperformance, opkcomm],
)
test('model_descriptor_tests', model_descriptor_tests)
test('base64_tests', base64_tests)
test('surface_painter_tests', surface_painter_tests)
test('gst_meta_wrapper_tests', gst_meta_wrapper_tests)
test('model_manager_tests', model_manager_tests)
test(
  'opchain_display_metadata_tests',
  python,
  args : [files('opchain_display_metadata_test.py'), opk_repository_root],
)
test(
  'release_tool_tests',
  python,
  args : [
    opk_repository_root / 'scripts/release/TestReleaseTool.py',
  ],
  timeout : 60,
)
test(
  'dependency_patch_tests',
  python,
  args : [opk_repository_root / 'scripts/private/tests/test_dependency_patches.py'],
)
test('matrix_operations_tests', matrix_operations_tests)
test('kalman_filter_tests', kalman_filter_tests)
test('hungarian_tests', hungarian_tests)
test('iou_tests', iou_tests)
test('yolo_parser_tests', yolo_parser_tests)
test('yolo26_instance_segmentation_parser_tests', yolo26_instance_segmentation_parser_tests)
test('yolo26_semantic_segmentation_parser_tests', yolo26_semantic_segmentation_parser_tests)
test('gaze_detection_parser_tests', gaze_detection_parser_tests)
test('rvm_parser_tests', rvm_parser_tests)
test('onnx_tensor_tests', onnx_tensor_tests)
onnx_telemetry_dependencies = [gstopkinfer, onnxops]
onnx_telemetry_args = [files('onnx_telemetry_test.py'), gstopkinfer.full_path()]
if python_ops_enabled
  onnx_telemetry_dependencies += python_ops
  onnx_telemetry_args += python_ops.full_path()
endif
test(
  'onnx_telemetry',
  python,
  args : onnx_telemetry_args,
  depends : onnx_telemetry_dependencies,
)
test('logging_tests', logging_tests)
test('logger_tests', logger_tests)
test(
  'logging_environment_tests',
  python,
  args : [files('logging_environment_test.py'), logging_environment_probe.full_path()],
  depends : logging_environment_probe,
)
test('performance_metrics_tests', performance_metrics_tests)
test(
  'mask_pipeline_tests',
  python,
  args : [files('mask_pipeline_test.py'), meson.project_build_root() / 'meson-out'],
  env : python_guest_script_test_env,
  depends : [gstopkinfer, gstopkosd, opkcomm, onnxops, stdops],
  timeout : 180,
  is_parallel : false,
)
test(
  'classification_pipeline_tests',
  python,
  args : [files('classification_pipeline_test.py'), meson.project_build_root() / 'meson-out'],
  env : python_guest_script_test_env,
  depends : [gstopkinfer, opkcomm, onnxops, stdops],
  timeout : 90,
  is_parallel : false,
)
test(
  'performance_pipeline_tests',
  python,
  args : [files('performance_pipeline_test.py'), meson.project_build_root() / 'meson-out'],
  env : python_guest_script_test_env,
  depends : [gstopkperformance, opkcomm],
  timeout : 60,
)
test(
  'opkcomm_action_pipeline_tests',
  # The devtools venv inherits distro GI and supplies the SDK's FlatBuffers dependency.
  test_python,
  args : [files('opkcomm_action_pipeline_test.py'), qos_delay_op.full_path(),
          opkcomm.full_path(), gstopkperformance.full_path(), gstopkinfer.full_path()],
  env : python_guest_script_test_env,
  depends : [qos_delay_op, opkcomm, gstopkperformance, gstopkinfer],
  timeout : 60,
)
test(
  'inference_region_pipeline_tests',
  test_python,
  args : [files('inference_region_pipeline_test.py'), qos_delay_op.full_path(),
          python_ops_enabled ? 'enabled' : 'disabled',
          gstopkinfer.full_path(), gstopktracker.full_path(), opkcomm.full_path()],
  env : python_guest_script_test_env,
  depends : [qos_delay_op, gstopkinfer, gstopktracker, opkcomm, stdops] +
            (python_ops_enabled ? [python_ops] : []),
  timeout : 60,
)
test(
  'roi_inference_oracle_tests',
  test_python,
  args : [files('roi_inference_oracle_test.py'), gstopkinfer.full_path(), opkcomm.full_path()],
  env : python_guest_script_test_env,
  depends : [gstopkinfer, opkcomm, onnxops, stdops],
  timeout : 180,
  is_parallel : false,
)
test('opktracker_matching_tests', opktracker_matching_tests)
test(
  'opkinfer_input_request_pipeline_tests',
  test_python,
  args : [files('opkinfer_input_request_pipeline_test.py'), qos_delay_op.full_path(),
          python_ops_enabled ? 'enabled' : 'disabled',
          gstopkinfer.full_path(), gstopktracker.full_path(), opkcomm.full_path()],
  env : python_guest_script_test_env,
  depends : [qos_delay_op, gstopkinfer, gstopktracker, opkcomm, stdops] +
            (python_ops_enabled ? [python_ops] : []),
  timeout : 60,
)
test('opktracker_tracking_output_tests', opktracker_tracking_output_tests)
opktracker_pipeline_tests = executable(
  'opktracker_pipeline_tests', ['opktracker_pipeline_test.cpp'],
  include_directories : [common_include],
  cpp_args : ['-DOPK_TRACKER_PATH="' + gstopktracker.full_path() + '"'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('opktracker_pipeline_tests', opktracker_pipeline_tests, depends : [gstopktracker])
test('webrtc_session_tests', webrtc_session_tests)
test(
  'pipeline_input_websocket_tests', gst_python,
  args : [files('pipeline_input_websocket_test.py'), opkinferpre.full_path(),
          gstopkinfer.full_path(), qos_delay_op.full_path()],
  depends : [opkinferpre, gstopkinfer, qos_delay_op, stdops],
  env : ['G_DEBUG=fatal-criticals'],
  timeout : 90,
  is_parallel : false,
)
test(
  'opksrc_audio',
  gst_python,
  args : [files('opksrc_audio_test.py'), opksrc.full_path()],
  depends : opksrc,
  env : ['G_DEBUG=fatal-criticals'],
  timeout : 20,
)
test(
  'opksrc_signaling',
  gst_python,
  args : [files('opksrc_signaling_test.py'), opksrc.full_path()],
  depends : opksrc,
  env : ['G_DEBUG=fatal-criticals'],
  timeout : 90,
)
test(
  'opksrc_signaling_helpers',
  gst_python,
  args : [files('opksrc_signaling_helpers_test.py')],
  env : ['G_DEBUG=fatal-criticals'],
  timeout : 20,
)
test(
  'opksrc_video_signaling',
  gst_python,
  args : [files('opksrc_video_signaling_test.py'), opksrc.full_path()],
  depends : opksrc,
  env : ['G_DEBUG=fatal-criticals'],
  timeout : 90,
)
test('gst_video_buffer_tests', gst_video_buffer_tests)
foreach endpoint : ['control', 'webrtc', 'runtime-logs', 'runtime-logs-empty', 'filter-targets']
  test(
    'opksink_websocket_json_' + endpoint,
    gst_python,
    args : [
      files('opksink_websocket_json_test.py'),
      opkinferpre.full_path(),
      endpoint,
      gstopkinfer.full_path(),
      qos_delay_op.full_path(),
    ] + (endpoint == 'filter-targets' ? [gstopktracker] : []),
    depends : [opkinferpre, gstopkinfer, qos_delay_op],
    is_parallel : false,
    timeout : 20,
  )
endforeach
test(
  'opksink_microphone_status',
  gst_python,
  args : [files('opksink_microphone_status_test.py'), opkinferpre.full_path(), opksrc.full_path()],
  depends : [opkinferpre, opksrc],
  env : ['G_DEBUG=fatal-criticals'],
  is_parallel : false,
  timeout : 20,
)
test(
  'opksink_configured_ports',
  gst_python,
  args : [files('opksink_configured_ports_test.py'), opkinferpre.full_path()],
  depends : opkinferpre,
)
test(
  'opksink_metadata_discovery',
  gst_python,
  args : [files('opksink_metadata_discovery_test.py'), opkinferpre.full_path(), opkcomm.full_path()],
  depends : [opkinferpre, opkcomm],
  env : ['G_DEBUG=fatal-criticals'],
)
test(
  'opksink_encoder_configuration',
  gst_python,
  args : [files('opksink_encoder_configuration_test.py'), opkinferpre.full_path()],
  depends : opkinferpre,
)
test(
  'opksink_http_body',
  gst_python,
  args : [files('opksink_http_body_test.py'), opkinferpre.full_path()],
  depends : opkinferpre,
  is_parallel : false,
)
test(
  'websocket_shutdown',
  gst_python,
  args : [files('websocket_shutdown_test.py'), opkinferpre.full_path(), opkcomm.full_path()],
  depends : [opkinferpre, opkcomm],
  env : ['G_DEBUG=fatal-criticals'],
)
foreach failed_element : [
  'vconv',
  'rtp_tee',
  'drain_fakesink',
  'audio_silence_src',
  'audio_tee',
  'audio_drain_fakesink',
]
  test(
    'opksink_factory_failure_' + failed_element,
    opksink_factory_failure_test,
    args : [opkinferpre.full_path(), 'factory', failed_element],
    depends : opkinferpre,
    is_parallel : false,
  )
endforeach
foreach failed_operation : [
  'add_vp8enc',
  'add_aconv',
  'pad_link_video_drain',
  'create_video_ghost_pad',
  'pad_link_audio_real',
  'pad_link_audio_drain',
]
  test(
    'opksink_operation_failure_' + failed_operation,
    opksink_factory_failure_test,
    args : [opkinferpre.full_path(), 'operation', failed_operation],
    depends : opkinferpre,
    is_parallel : false,
  )
endforeach
test('runtime_pipeline_tests', runtime_pipeline_tests, depends : [gstopkperformance])
if mlwl_enabled
  test(
    'mlwl_startup_pipeline_tests',
    gst_python,
    args : [files('mlwl_startup_pipeline_test.py'), gstopkinfer.full_path(), mlwl_ops.full_path()],
    depends : [gstopkinfer, mlwl_ops],
  )
endif
test('image_conversion_oracle_test', image_conversion_oracle_test)
test('paddle_ocr_preprocess_tests', paddle_ocr_preprocess_tests,
  depends : image_preprocess_role_dependencies, env : image_preprocess_role_env)
test('paddle_ocr_parser_tests', paddle_ocr_parser_tests)
test(
  'python_guest_script_executor_tests',
  python,
  args : [
    files('python_guest_script_executor_test.py'),
    python_guest_script_executor.full_path(),
    files('python_guest/seed_boxes.py'),
    files('python_guest/scale_boxes.py'),
  ],
  depends : python_guest_script_executor,
  env : python_guest_script_test_env,
)

if node.found() and npm.found()
  test(
    'model_ui_tests',
    node,
    args : [
      '--test',
      meson.project_source_root() / 'web/content/models.test.mjs',
    ],
  )
  test(
    'opksink_web_tests',
    opksink_web,
    args : ['test'],
    workdir : meson.project_source_root() / '..',
    timeout : 60,
  )
  test(
    'opksink_web_bundle_check',
    opksink_web,
    args : ['check'],
    workdir : meson.project_source_root() / '..',
  )
endif


pcm_ring_buffer_tests = executable(
  'pcm_ring_buffer_tests',
  ['pcm_ring_buffer_test.cpp', '../common/opk/PcmRingBuffer.cpp', '../common/mediaio/Common.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep],
)
test('pcm_ring_buffer_tests', pcm_ring_buffer_tests)

# A model-free inference interface for testing audio scheduling through opkinfer.
audio_window_op = shared_module(
  'opk-test-audio-window',
  ['audio_window_op.cpp'],
  include_directories : [common_include],
  dependencies : [opk_deps],
  link_with : [common],
  name_prefix : '',
  gnu_symbol_visibility : 'default',
  install : false,
)
test(
  'audio_window_pipeline_tests',
  gst_python,
  args : [files('audio_window_pipeline_test.py'), audio_window_op.full_path(), gstopkinfer.full_path(), stdops.full_path()],
  depends : [gstopkinfer, audio_window_op, stdops],
)

test(
  'audio_metadata_pipeline_tests',
  python,
  args : [files('audio_metadata_pipeline_test.py'), meson.project_build_root() / 'meson-out'],
  env : python_guest_script_test_env,
  depends : [audio_window_op, gstopkinfer, opkcomm, stdops],
  timeout : 60,
)

turn_detector_tests = executable(
  'turn_detector_tests',
  ['turn_detector_test.cpp', '../ops-std/TurnDetectorOp.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('turn_detector_tests', turn_detector_tests)

smart_turn_parser_tests = executable(
  'smart_turn_parser_tests',
  ['smart_turn_parser_test.cpp', '../ops-std/postproc/SmartTurnParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('smart_turn_parser_tests', smart_turn_parser_tests)

generic_audio_preprocess_tests = executable(
  'generic_audio_preprocess_tests',
  ['generic_audio_preprocess_test.cpp', '../ops-std/GenericAudioPreprocessOp.cpp', '../ops-std/preproc/GenericAudioTensorBuilder.cpp', '../ops-std/preproc/CpuLogMelSpectrogram.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps, gstfft_dep],
  link_with : [common],
)
test('generic_audio_preprocess_tests', generic_audio_preprocess_tests)

# Audio media boundary and GStreamer mapping lifetime.
audio_frame_tests = executable(
  'audio_frame_tests',
  ['audio_frame_test.cpp'],
  include_directories : [common_include],
  dependencies : [opk_deps, gtest_main_dep, gtest_dep],
  link_with : [common],
)
test('audio_frame_tests', audio_frame_tests)

# Raw UltraFace logits must be decoded explicitly; probability outputs stay unchanged.
ultraface_parser_tests = executable(
  'ultraface_parser_tests',
  ['ultraface_parser_test.cpp', '../ops-std/postproc/UltrafaceParser.cpp'],
  include_directories : [common_include, include_directories('../ops-std')],
  cpp_args: ['-DFMT_HEADER_ONLY'],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('ultraface_parser_tests', ultraface_parser_tests, workdir : opk_repository_root)

cpu_log_mel_spectrogram_tests = executable(
  'cpu_log_mel_spectrogram_tests',
  ['cpu_log_mel_spectrogram_test.cpp', '../ops-std/preproc/CpuLogMelSpectrogram.cpp'],
  include_directories: [common_include, include_directories('../ops-std')],
  dependencies: [gtest_main_dep, gtest_dep, opk_deps, gstfft_dep],
  link_with: [common],
)
test('cpu_log_mel_spectrogram_tests', cpu_log_mel_spectrogram_tests)

audio_parser_tests = executable(
  'audio_parser_tests',
  ['audio_parser_test.cpp', '../ops-std/postproc/VoiceActivityParser.cpp',
   '../ops-std/postproc/KeywordClassificationParser.cpp',
   '../ops-std/postproc/AudioEventClassificationParser.cpp',
   '../ops-std/postproc/PitchEstimationParser.cpp'],
  include_directories: [common_include, include_directories('../ops-std')],
  dependencies: [gtest_main_dep, gtest_dep, opk_deps],
  link_with: [common],
)
test('audio_parser_tests', audio_parser_tests)

voice_pipeline_output_tests = executable(
  'voice_pipeline_output_tests',
  'voice_pipeline_output_test.cpp',
  include_directories: [common_include, include_directories('../examples/voice-pipeline')],
  dependencies: [gtest_main_dep, gtest_dep, fmt_dep, open_perception_kit_dep],
  link_with: [common],
)
test('voice_pipeline_output_tests', voice_pipeline_output_tests)

test('opchain_exec_packet', python,
  args: [files('opchain_exec_packet_test.py'), opchain_exec.full_path(), qos_delay_op.full_path(),
         opk_repository_root / 'data/images/GettyImages-1129703310-thumbnail.jpg',
         pipeline_exec.full_path()],
  env: python_guest_script_test_env,
  depends: [opchain_exec, pipeline_exec, qos_delay_op, gstopkinfer],
)

test('voice_pipeline_cli', python,
  args: [files('voice_pipeline_cli_test.py'), voice_pipeline.full_path()],
  depends: voice_pipeline,
)

prompt_inputs_tests = executable(
  'prompt_inputs_tests',
  ['prompt_inputs_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('prompt_inputs_tests', prompt_inputs_tests)

prompt_adapter_tests = executable(
  'prompt_adapter_tests',
  ['prompt_adapter_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('prompt_adapter_tests', prompt_adapter_tests)

numerical_prompt_tests = executable(
  'numerical_prompt_tests',
  [
    'numerical_prompt_test.cpp',
    '../ops-std/GenericImagePreprocessOp.cpp',
    '../ops-std/MobileSamBoxInputOp.cpp',
    '../ops-std/postproc/MobileSamMaskParser.cpp',
    '../ops-std/preproc/GenericImageTensorBuilder.cpp',
    '../ops-std/preproc/CpuImageKernels.cpp',
    '../ops-std/preproc/CpuImageKernelsI420.cpp',
    '../ops-std/preproc/CpuImageKernelsNv12.cpp',
    '../ops-std/preproc/CpuImageKernelsYuy2.cpp',
  ],
  include_directories : [common_include, include_directories('../ops-std')],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('numerical_prompt_tests', numerical_prompt_tests)


prompt_probe_op = shared_module(
  'opk-test-prompt-probe',
  ['prompt_probe_op.cpp'],
  include_directories : [common_include],
  dependencies : [opk_deps],
  link_with : [common],
  name_prefix : '',
  gnu_symbol_visibility : 'default',
  install : false,
)

prompt_inference_tests = executable(
  'prompt_inference_tests',
  ['prompt_inference_test.cpp'],
  cpp_args : [
    '-DOPKPROMPT_PLUGIN_PATH="' + gstopkprompt.full_path() + '"',
    '-DOPKINFER_PLUGIN_PATH="' + gstopkinfer.full_path() + '"',
  ],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps, dependency('gstreamer-app-1.0')],
  link_with : [common],
)
prompt_inference_dependencies = [gstopkprompt, gstopkinfer, prompt_probe_op]
if python_ops_enabled
  prompt_inference_dependencies += [python_ops, onnxops, stdops]
endif
test('prompt_inference_tests', prompt_inference_tests,
  env : [
    'LD_LIBRARY_PATH=' + fs.parent(common.full_path()) + ':' + onnx_libdir,
  ],
  depends : prompt_inference_dependencies,
  timeout : 60,
)


prompt_stage_test_ops = shared_module(
  'opk-test-prompt-stages',
  ['prompt_stage_test_ops.cpp'],
  include_directories : [common_include],
  dependencies : [opk_deps],
  link_with : [common],
  name_prefix : '',
  gnu_symbol_visibility : 'default',
  install : false,
)

prompt_stage_lifecycle_tests = executable(
  'prompt_stage_lifecycle_tests',
  ['prompt_stage_lifecycle_test.cpp'],
  include_directories : [common_include],
  cpp_args : [
    '-DOPK_STAGE_TEST_OPS_PATH="' + prompt_stage_test_ops.full_path() + '"',
    '-DOPK_STDOPS_PATH="' + stdops.full_path() + '"',
  ],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('prompt_stage_lifecycle_tests', prompt_stage_lifecycle_tests,
  depends : [prompt_stage_test_ops, stdops],
)


prompt_codec_tests = executable(
  'prompt_codec_tests',
  ['prompt_codec_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('prompt_codec_tests', prompt_codec_tests)

query_prompt_tests = executable(
  'query_prompt_tests',
  ['query_prompt_test.cpp'],
  include_directories : [ common_include ],
  dependencies : [ opk_deps, gtest_dep, gtest_main_dep ],
  link_with : [ common ],
)
test('query_prompt_tests', query_prompt_tests)

if python_ops_enabled
  query_model_tests = executable(
    'query_model_tests',
    ['query_model_test.cpp'],
    include_directories : [common_include, include_directories('../ops-python', '../ops-onnx')],
    dependencies : [gtest_main_dep, gtest_dep, python_ops_test_dep],
    link_with : [common],
    cpp_args : [
      '-DOPK_QUERY_PYTHON_OPS="' + python_ops.full_path() + '"',
      '-DOPK_QUERY_ONNX_OPS="' + onnxops.full_path() + '"',
      '-DOPK_QUERY_STD_OPS="' + stdops.full_path() + '"',
    ],
  )
  test('query_model_tests', query_model_tests,
    depends : [python_ops, onnxops, stdops], timeout : 180)
endif

image_resize_tests = executable(
  'image_resize_tests',
  ['image_resize_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('image_resize_tests', image_resize_tests)

# Keep the authored test fixture separate from downloadable model artifacts.
configure_file(
  input : 'data/dynamic-identity/identity.protobuf',
  output : 'dynamic-identity.onnx',
  copy : true,
)
dynamic_identity_descriptor = configure_file(
  input : 'data/dynamic-identity/model.json',
  output : 'model-dynamic-identity.json',
  copy : true,
)
onnx_dynamic_input_tests = executable(
  'onnx_dynamic_input_tests',
  ['onnx_dynamic_input_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, onnx_backend_dep],
  cpp_args : ['-DOPK_DYNAMIC_IDENTITY_DESCRIPTOR="' + dynamic_identity_descriptor.full_path() + '"'],
  link_with : [common],
)
test('onnx_dynamic_input_tests', onnx_dynamic_input_tests, timeout : 180)

bilinear_model_tests = executable(
  'bilinear_model_tests',
  ['bilinear_model_test.cpp'],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('bilinear_model_tests', bilinear_model_tests)

prompt_control_tests = executable(
  'prompt_control_tests',
  ['prompt_control_test.cpp', '../elements/opksink/prompt_control.cpp', '../elements/opksink/prompt_targets.cpp'],
  cpp_args : [
    '-DOPKPROMPT_PLUGIN_PATH="' + gstopkprompt.full_path() + '"',
    '-DOPKINFER_PLUGIN_PATH="' + gstopkinfer.full_path() + '"',
    '-DOPKSINK_PLUGIN_PATH="' + opkinferpre.full_path() + '"',
  ],
  include_directories : [common_include],
  dependencies : [gtest_main_dep, gtest_dep, opk_deps],
  link_with : [common],
)
test('prompt_control_tests', prompt_control_tests,
  env : [
    'LD_LIBRARY_PATH=' + fs.parent(common.full_path()),
    'G_DEBUG=fatal-criticals',
    'OPK_CONTROL_TEST_CHAIN=' + meson.current_source_dir() / 'data/prompt-control/opchain.json',
  ],
  depends : [gstopkprompt, gstopkinfer, opkinferpre, prompt_probe_op],
  timeout : 60,
)

prompt_control_env = environment()
prompt_control_env.set('G_DEBUG', 'fatal-criticals')
prompt_control_env.prepend('PYTHONPATH', perception_python_sdk_path)

test(
  'opksink_prompt_control',
  test_python,
  args : [files('opksink_prompt_control_test.py'), opkinferpre.full_path(), gstopkprompt.full_path(), gstopkinfer.full_path()],
  depends : [opkinferpre, gstopkprompt, gstopkinfer, prompt_probe_op],
  env : prompt_control_env,
  is_parallel : false,
  timeout : 90,
)
