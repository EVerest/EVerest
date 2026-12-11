# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

import os
import sys
import csv
import subprocess

from pathlib import Path
from filetestgenerator import FileTestGenerator
from valuegenerator import AcrossFileGenerator, ValueGenerator

print("Running API Serialisation Test Autogenerator")

code_path = sys.argv[1]
test_path = sys.argv[2]
skip_path = sys.argv[3]
write_path = sys.argv[4]
date_time_fields_path = sys.argv[5]
json_object_fields_path = sys.argv[6]

name = "API.hpp"

across_file_generator = AcrossFileGenerator()
generators = []


def write_if_changed(path, content):
    if os.path.exists(path):
        with open(path) as existing_file:
            if existing_file.read() == content:
                return

    with open(path, 'w') as out_file:
        out_file.write(content)


def format_code(path, content):
    try:
        return subprocess.run(["clang-format", "--assume-filename=" + path],
                              input=content, capture_output=True, text=True,
                              check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return content


def write_tests(generator):
    Path(write_path).mkdir(parents=True, exist_ok=True)

    hpp_path = generator.get_file_path("hpp")
    write_if_changed(hpp_path, format_code(hpp_path, generator.get_code_hpp()))

    cpp_path = generator.get_file_path("cpp")
    write_if_changed(cpp_path, format_code(cpp_path, generator.get_code_cpp()))


def get_make_contents():
    result = "target_sources(${TEST_TARGET_NAME} PRIVATE\n"
    for generator in generators:
        result += "    " + generator.get_name() + ".cpp\n"
    result += ")"
    return result


def get_deny_list():
    deny_lists = {}
    with open(skip_path, newline='') as csvfile:
        deny_lists_reader = csv.reader(csvfile, delimiter=',', quotechar='"')
        for row in deny_lists_reader:
            deny_lists[row[0]] = row[1:]
    return deny_lists


def get_single_deny_list(deny_lists, file_to_test):
    single_deny_list = []
    for key in deny_lists.keys():
        if key in file_to_test:
            single_deny_list = deny_lists[key]
    return single_deny_list


def get_struct_fields(path):
    struct_fields = set()
    with open(path, newline='') as csvfile:
        for row in csv.reader(csvfile, delimiter=',', quotechar='"'):
            for field in row[1:]:
                struct_fields.add((row[0], field))
    return struct_fields


deny_lists = get_deny_list()
ValueGenerator.date_time_fields = get_struct_fields(date_time_fields_path)
ValueGenerator.json_object_fields = get_struct_fields(json_object_fields_path)
license_header = ""
api_files_found = False
for root, dirs, files in os.walk(code_path):
    if name in files:
        file_to_test = os.path.join(root, name)
        print("Generating test for: ", file_to_test)
        api_files_found = True
        generator = FileTestGenerator(
            file_to_test, write_path, across_file_generator, code_path, license_header,
            get_single_deny_list(deny_lists, file_to_test))
        generators.append(generator)
if not api_files_found:
    raise FileNotFoundError(
        "API files were not found in include directory\nExpected for example: {include}/everest_api_types/auth/API.hpp\nInclude path that was given is: " + code_path)

for generator in generators:
    generator.generate_code(with_warning=True)

for generator in generators:
    write_tests(generator)

write_if_changed(write_path + "CMakeLists.txt", get_make_contents())
