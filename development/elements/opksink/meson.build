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


asio_dep = dependency('asio', required: true,
                             fallback: ['asio', 'asio_dep'])
websocketpp_dep = dependency('websocketpp', required: true,
                             fallback: ['websocketpp', 'websocketpp_dep'])
openssl_dep = dependency('openssl', required : true)
gst_rtp_dep = dependency('gstreamer-rtp-1.0', required: true)

pipeline_input_schema = import('fs').read(opk_repository_root / 'schemas/control/v1/pipeline-input.schema.json')
if pipeline_input_schema.contains(')OPKSCHEMA"')
  error('Pipeline input schema contains the embedded raw-string terminator')
endif
pipeline_input_configuration = configuration_data()
pipeline_input_configuration.set('PIPELINE_INPUT_SCHEMA', pipeline_input_schema)
configure_file(input : 'PipelineInputSchema.h.in', output : 'PipelineInputSchema.h',
               configuration : pipeline_input_configuration)
pipeline_input = static_library(
  'opk-pipeline-input', 'pipeline_input.cpp',
  dependencies : [jsoncons_dep, nlohmann_dep, tl_expected_dep],
  install : false,
)
pipeline_input_dep = declare_dependency(
  include_directories : include_directories('.'),
  dependencies : [nlohmann_dep, tl_expected_dep],
  link_with : pipeline_input,
)

opksink_cpp_args = []
if deb_package
  opksink_cpp_args += ['-DOPK_INSTALLED_FILTER_SCRIPT_DIR="/usr/share/opk/config/filters"']
endif
if get_option('tests') or get_option('debug')
  opksink_cpp_args += ['-DOPK_ENABLE_FACTORY_FAILURE_INJECTION']
endif

opkinferpre = shared_module(
  'opksink',                   
  sources: [
    'opksink.cpp',
    'http_server.cpp',
    'webrtc_session.cpp',
    'webrtc_ws.cpp',
    'ctrl_ws.cpp',
    'runtime_log_ws.cpp',
    'prompt_control.cpp',
    'prompt_targets.cpp',
    'detection_filter_editor.cpp',
    'utils.cpp',
    'model.cpp',
    'model_group.cpp',
    'model_manager.cpp'
  ],
  cpp_args: opksink_cpp_args,
  include_directories: [common_include],
  dependencies: [opk_deps, asio_dep, websocketpp_dep, openssl_dep, gst_rtp_dep, pipeline_input_dep],
  gnu_symbol_visibility: 'hidden', 
  link_with: [ common ],
  install: release_package,
  install_dir: get_option('libdir') / 'gstreamer-1.0',
  install_rpath: '$ORIGIN/../opk',
)

opksink_factory_failure_test = executable(
  'opksink_factory_failure_test',
  ['../../tests/opksink_factory_failure_test.cpp'],
  dependencies : [gst_dep, glib_dep],
  build_by_default : get_option('tests'),
  install : false,
)
