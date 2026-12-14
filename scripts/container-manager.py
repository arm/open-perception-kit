#!/usr/bin/env python3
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

"""List and clean up Open Perception Kit containers on the active Docker host."""

import argparse
from collections import defaultdict
import curses
from dataclasses import dataclass
import json
import os
from pathlib import PurePosixPath
import re
import subprocess
import sys
import textwrap


COMPOSE_LABEL_PREFIX = "com.docker.compose."
OPK_SERVICES = {"opk-dev", "opk-dev-rich", "opk-build-base"}
OPK_IMAGE_REPOSITORIES = {"open-perception-kit-dev", "open-perception-kit-build-base",
                          "perception-experience-kit-dev", "perception-experience-kit-build-base"}
OPK_RUNTIME_ENV = "OPK_PYTHON_RUNTIME_VENV=/opt/opk-venvs/python-ops-runtime"
ORPHAN_HEADING = "Unknown/orphaned TURN containers"
POSSIBLE_HEADING = "Possible OPK containers (image alias only)"
HEADER_ROWS = 2
ENTER_KEYS = (curses.KEY_ENTER, ord("\n"), ord("\r"))
ESCAPE_KEY = 27


def docker(*args, missing_image_ok=False):
    try:
        return subprocess.check_output(["docker", *args], text=True, stderr=subprocess.PIPE)
    except subprocess.CalledProcessError as error:
        if missing_image_ok and re.fullmatch(r"(?:Error(?: response from daemon)?: )?No such (?:image|object): .+",
                                             error.stderr.strip(), re.IGNORECASE):
            return ""
        raise


@dataclass(frozen=True)
class Container:
    id: str
    name: str
    state: str
    image_id: str
    image_ref: str
    project: str
    folder: str
    is_opk_main: bool
    is_relay: bool
    network_target_ids: frozenset
    image_mounts: tuple
    possible_opk: bool

    @property
    def checkout(self):
        return self.folder or f"{self.name} (no checkout folder)"


def list_container_ids():
    return docker("container", "ls", "-aq", "--no-trunc").split()


def run_on_existing_containers(command, ids):
    """Retry a batch on its surviving IDs when a container disappears."""
    while ids:
        try:
            return docker("container", command, *ids)
        except subprocess.CalledProcessError:
            remaining = set(list_container_ids())
            if remaining.issuperset(ids):
                raise
            ids = [container_id for container_id in ids if container_id in remaining]
    return ""


def get_container_metadata():
    """Return Docker metadata for all running and stopped containers in the active context."""
    return json.loads(run_on_existing_containers("inspect", list_container_ids()) or "[]")


def list_images():
    rows = docker("image", "ls", "-a", "--digests", "--no-trunc",
                  "--format", "{{.ID}} {{.Repository}} {{.Tag}} {{.Digest}}")
    for row in rows.splitlines():
        image_id, repository, tag, digest = row.split()
        if tag != "<none>":
            reference = f"{repository}:{tag}"
        elif repository != "<none>" and digest != "<none>":
            reference = f"{repository}@{digest}"
        else:
            reference = image_id
        yield image_id, familiar_image_ref(reference)


def inspect_image(image_id):
    result = docker("image", "inspect", image_id, missing_image_ok=True)
    return json.loads(result)[0] if result else {}


def familiar_image_ref(reference):
    registry, _, path = reference.partition("/")
    if registry in ("docker.io", "index.docker.io") and path:
        reference = path
    if reference.startswith("library/") and reference.count("/") == 1:
        return reference.split("/", 1)[1]
    return reference


def image_repository(reference):
    return re.sub(r":[^/:]+$", "", reference.partition("@")[0])


def is_image_id(reference, image_id):
    return reference == image_id or (len(reference) >= 12 and image_id.startswith("sha256:" + reference))


def resolve_network_targets(network_mode, container_ids, ids_by_name):
    if not network_mode.startswith("container:"):
        return frozenset()
    reference = network_mode.partition(":")[2]
    if reference in container_ids:
        return frozenset((reference,))
    named_id = ids_by_name.get(reference.lstrip("/"))
    if named_id:
        return frozenset((named_id,))
    # Only a unique prefix identifies an owner. Protect all candidates during cleanup.
    return frozenset(container_id for container_id in container_ids if reference and container_id.startswith(reference))


def find_checkout_folder(labels, project, mounts):
    working_dir = labels.get(COMPOSE_LABEL_PREFIX + "project.working_dir", "") if project else ""
    if PurePosixPath(working_dir).name == ".devcontainer":
        working_dir = str(PurePosixPath(working_dir).parent)
    folder = labels.get("devcontainer.local_folder") or working_dir
    source = next((mount["Source"] for mount in mounts
                   if mount["Type"] == "bind" and mount["Destination"] == "/work"), "")
    if source.startswith("/host_mnt/"):
        desktop_folder = source[len("/host_mnt"):]
        if desktop_folder in (folder, working_dir):
            return desktop_folder
    return source or folder


def image_mounts(details):
    return tuple(mount["Name"] for mount in details["Mounts"] if mount["Type"] == "image")


def list_containers():
    metadata = get_container_metadata()
    if not metadata:
        return []
    ids_by_name = {details["Name"].lstrip("/"): details["Id"] for details in metadata}
    container_ids = set(ids_by_name.values())
    images = {}
    containers = []
    for details in metadata:
        config = details["Config"]
        labels = config["Labels"] or {}
        # A plain docker run can inherit project/service labels from a Compose-built image.
        created_by_compose = COMPOSE_LABEL_PREFIX + "config-hash" in labels
        project = labels.get(COMPOSE_LABEL_PREFIX + "project", "") if created_by_compose else ""
        service = labels.get(COMPOSE_LABEL_PREFIX + "service", "")
        image_ref = familiar_image_ref(config["Image"])
        repository = image_repository(image_ref)
        image_id = details["Image"]
        is_relay = repository == "coturn/coturn"
        is_opk = (service in OPK_SERVICES or repository in OPK_IMAGE_REPOSITORIES
                  or OPK_RUNTIME_ENV in (config["Env"] or []))
        possible_opk = False
        if not is_relay and not is_opk:
            if image_id not in images:
                images[image_id] = inspect_image(image_id)
            image = images[image_id]
            is_opk = OPK_RUNTIME_ENV in ((image.get("Config") or {}).get("Env") or [])
            if is_image_id(image_ref, image_id) and not is_opk:
                aliases = {image_repository(familiar_image_ref(ref)) for ref in
                           (image.get("RepoTags") or []) + (image.get("RepoDigests") or [])}
                is_relay = service == "coturn" and "coturn/coturn" in aliases
                possible_opk = not is_relay and bool(aliases & (OPK_IMAGE_REPOSITORIES | {"coturn/coturn"}))
        containers.append(Container(
            id=details["Id"], name=details["Name"].lstrip("/"), state=details["State"]["Status"],
            image_id=image_id, image_ref=image_ref,
            project=project, is_opk_main=is_opk and not is_relay, is_relay=is_relay,
            folder=find_checkout_folder(labels, project, details["Mounts"]),
            network_target_ids=resolve_network_targets(
                details["HostConfig"]["NetworkMode"], container_ids, ids_by_name),
            image_mounts=image_mounts(details), possible_opk=possible_opk,
        ))
    return containers


def relay_ownership(relay, inventory):
    """Return proven checkout folders and IDs of containers that may depend on the relay."""
    network_users = {container for container in inventory if relay.id in container.network_target_ids}
    folders = {user.checkout for user in network_users if user.is_opk_main and len(user.network_target_ids) == 1}
    project_users = {container for container in inventory if container.is_opk_main and relay.project
                     and container.project == relay.project and (not relay.folder or container.folder == relay.folder)}
    project_folders = {user.checkout for user in project_users}
    if len(project_folders) == 1:
        folders.update(project_folders)
    return folders, {user.id for user in network_users | project_users}


def group_containers(inventory):
    folders = defaultdict(list)
    mains = [container for container in inventory if container.is_opk_main]
    for main in mains:
        folders[main.checkout].append(main)
    orphaned = []
    for relay in inventory:
        if not relay.is_relay:
            continue
        owners, _ = relay_ownership(relay, mains)
        for label in owners:
            folders[label].append(relay)
        if not owners:
            label = f"{relay.name} ({relay.folder})" if relay.folder else relay.name
            orphaned.append((label, [relay]))
    for members in folders.values():
        members.sort(key=lambda container: (container.is_relay, container.name))
    possible = [(f"{container.name} ({container.folder})" if container.folder else container.name, [container])
                for container in inventory if container.possible_opk]
    return sorted(folders.items()) + sorted(orphaned) + sorted(possible), len(folders)


def group_headings(groups, workspace_count):
    headings = {}
    for index in range(workspace_count, len(groups)):
        heading = ORPHAN_HEADING if groups[index][1][0].is_relay else POSSIBLE_HEADING
        if heading not in headings.values():
            headings[index] = heading
    return headings


def keep_shared_relays(selected, inventory, messages):
    selected_ids = {container.id for container in selected}
    removable = []
    for container in selected:
        if container.is_relay:
            _, users = relay_ownership(container, inventory)
            if users - selected_ids:
                messages.append(f"Keeping shared TURN relay {container.name} (another container may use it).")
                continue
        removable.append(container)
    return removable


def print_groups(groups, workspace_count):
    headings = group_headings(groups, workspace_count)
    for index, (folder, members) in enumerate(groups):
        if index in headings:
            print(headings[index])
        if index >= workspace_count:
            print(f"[{index + 1}] {printable(folder)}  [{members[0].state}]")
            continue
        print(f"[{index + 1}] {printable(folder)}")
        for container in members:
            print(f"    {container.name}  [{container.state}]{' (TURN relay)' if container.is_relay else ''}")


def printable(value):
    return "".join(char if char.isprintable() else "?" for char in value)


def draw_menu(screen, title, rows, start, footer, cursor=None):
    screen.erase()
    height, width = screen.getmaxyx()
    width -= 1
    page = height - len(footer) - HEADER_ROWS
    if page < 1 or width < 1:
        raise curses.error("Terminal too small to display the menu")
    screen.addnstr(0, 0, title, width, curses.A_BOLD)
    screen.addnstr(1, 0, "-" * width, width)
    for index, row in enumerate(rows[start:start + page], start):
        screen.addnstr(HEADER_ROWS + index - start, 0, row, width, curses.A_REVERSE if index == cursor else 0)
    for y, line in enumerate(footer, height - len(footer)):
        screen.addnstr(y, 0, line, width)


def interactive_menu(screen, title, groups, workspace_count, inventory, status):
    labels = [printable(label) for label, _ in groups]
    headings = group_headings(groups, workspace_count)
    all_workspaces_index = len(groups)
    reset_host_index = all_workspaces_index + 1
    cursor = 0
    checked = set()
    with_images = False
    while True:
        options = [("[x] " if index in checked else "[ ] ") + label for index, label in enumerate(labels)]
        options.extend(("All OPK workspaces", "Reset entire Docker host"))
        details = (", ".join(f"{container.name} ({container.state})" for container in groups[cursor][1])
                   if cursor < len(groups) else "")
        containers_mark, images_mark = (" ", "x") if with_images else ("x", " ")
        mode = f"1 [{containers_mark}] Containers only    2 [{images_mark}] Containers and images"
        if cursor == reset_host_index:
            mode = "Host-wide reset includes unrelated containers and images."
        footer = [status or details, mode, "Up/Down: move  Space: mark  1/2: mode  Enter: preview  r: refresh  q: quit"]
        height, _ = screen.getmaxyx()
        row = cursor
        for index, heading in sorted(headings.items(), reverse=True):
            options.insert(index, heading)
            if cursor >= index:
                row += 1
        start = max(0, row - max(1, height - len(footer) - HEADER_ROWS) + 1)
        draw_menu(screen, title, options, start, footer, row)
        key = screen.getch()
        status = ""
        if key in (ord("q"), ESCAPE_KEY):
            return None
        if key == ord("r"):
            return ""
        if key in (curses.KEY_UP, ord("k")):
            cursor = max(0, cursor - 1)
        elif key in (curses.KEY_DOWN, ord("j")):
            cursor = min(reset_host_index, cursor + 1)
        elif key == ord(" ") and cursor < len(groups):
            checked.symmetric_difference_update({cursor})
        elif key in (ord("1"), ord("2")):
            with_images = key == ord("2")
        elif key in ENTER_KEYS:
            if cursor == reset_host_index:
                result = preview_cleanup(screen, title, inventory, whole_host=True)
            else:
                indexes = range(workspace_count) if cursor == all_workspaces_index else sorted(checked or {cursor})
                selected = [groups[index] for index in indexes]
                result = preview_cleanup(screen, title, inventory, selected, with_images=with_images)
            if result:
                return result


def images_in_use(dependencies, messages):
    image_ids, mounts = set(), set()
    for image_id, image_refs in dependencies:
        image_ids.add(image_id)
        mounts.update(image_refs)
    for mount in mounts:
        # Docker exposes the original mount reference. A tag can point elsewhere since creation.
        if re.fullmatch(r"(?:sha256:)?[0-9a-f]{64}", mount):
            image_ids.add("sha256:" + mount.split(":")[-1])
            continue
        if "@" in mount:
            image_id = docker("image", "inspect", "--format", "{{.Id}}", mount, missing_image_ok=True).strip()
            if image_id:
                image_ids.add(image_id)
                continue
        messages.append(f"Keeping images because Docker cannot identify the original image for mount {mount}.")
        return None
    return image_ids


def find_images_to_remove(selected, inventory, whole_host, messages):
    others = set(inventory).difference(selected)
    other_image_ids = images_in_use(((container.image_id, container.image_mounts) for container in others), messages)
    if other_image_ids is None:
        return {}
    other_projects = {container.project for container in others if container.is_opk_main}
    build_projects = {container.project for container in selected if container.is_opk_main and container.project}
    base_projects = {f"{project}-build-base:latest": project for project in build_projects - other_projects}
    selected_refs = defaultdict(set)
    for container in selected:
        refs = selected_refs[container.image_id]
        ref = container.image_ref
        if not is_image_id(ref, container.image_id):
            refs.add(ref if ":" in ref.rsplit("/", 1)[-1] else ref + ":latest")
    targets = defaultdict(list)
    images = {}
    for image_id, reference in list_images():
        if image_id in other_image_ids:
            continue
        selected_image = image_id in selected_refs and (reference == image_id or reference in selected_refs[image_id])
        base_project = base_projects.get(reference)
        if not (whole_host or selected_image or base_project):
            continue
        if image_id not in images:
            images[image_id] = inspect_image(image_id)
        image = images[image_id]
        if not image:
            continue
        if not (whole_host or selected_image):
            labels = (image.get("Config") or {}).get("Labels") or {}
            if (labels.get(COMPOSE_LABEL_PREFIX + "project") != base_project or
                    labels.get(COMPOSE_LABEL_PREFIX + "service") != "opk-build-base"):
                continue
        if approved_image_ref(image, reference):
            targets[image_id].append(reference)
        else:
            messages.append(f"Keeping {reference} (no safe removal reference for this image).")
    for image_id in sorted(selected_refs.keys() & other_image_ids):
        messages.append(f"Keeping shared image {image_id[:19]} (used by another container).")
    return targets


def remove_containers(selected, messages):
    for relay in (False, True):
        batch = [container for container in selected if container.is_relay == relay]
        if batch and relay:
            batch = keep_shared_relays(batch, list_containers(), messages)
        ids = [container.id for container in batch]
        run_on_existing_containers("stop", ids)
        run_on_existing_containers("rm", ids)


def approved_image_ref(image, reference):
    image_id = image["Id"]
    tags = {familiar_image_ref(tag) for tag in image["RepoTags"] or []}
    aliases = tags | {familiar_image_ref(digest) for digest in image["RepoDigests"] or []}
    if reference == image_id:
        return image_id if not aliases else None
    if "@" in reference:
        # Docker can untag every tag in the same repository when removing a digest.
        tag_prefix = reference.partition("@")[0] + ":"
        if reference in aliases and not any(alias.startswith(tag_prefix) for alias in tags):
            return reference
    elif reference in tags and (image.get("Descriptor") or {}).get("digest") == image_id:
        # The containerd store resolves both parts when Docker processes the removal.
        return f"{reference}@{image_id}"
    return None


def remove_images(images, messages):
    in_use = images_in_use(((item["Image"], image_mounts(item)) for item in get_container_metadata()), messages)
    if in_use is None:
        return
    for image_id, references in images.items():
        if image_id in in_use:
            messages.append(f"Keeping image {image_id[:19]} (now in use).")
            continue
        image = None
        for reference in references:
            # Removing by ID or digest can also remove aliases. Recheck those immediately before removal.
            if image is None or reference == image_id or "@" in reference:
                image = inspect_image(image_id)
                if not image:
                    break
            target = approved_image_ref(image, reference)
            if not target:
                messages.append(f"Skipped {reference} (the approved reference could not be verified for removal).")
                continue
            try:
                if not docker("image", "rm", "--no-prune", target, missing_image_ok=True):
                    messages.append(f"Skipped {reference} (the approved reference disappeared or changed).")
            except subprocess.CalledProcessError as error:
                if not error.stderr.startswith("Error response from daemon: conflict:"):
                    raise
                messages.append(f"Keeping {reference}. {error.stderr.strip()}")


def text_menu(title, groups, workspace_count, inventory):
    choice = input("Groups (e.g. 1 3) or [a]ll OPK; add +images to include images. "
                   "[h]ost-wide reset, [r]efresh, [q]uit: ").strip().lower()
    if choice in ("q", ""):
        return None
    if choice == "h":
        return preview_cleanup(None, title, inventory, whole_host=True)
    if choice == "r":
        return ""
    by_number = {str(number): group for number, group in enumerate(groups, 1)}
    tokens = choice.replace(",", " ").split()
    numbers = dict.fromkeys(token for token in tokens if token != "+images")
    if numbers.keys() == {"a"}:
        selected = groups[:workspace_count]
    elif numbers and numbers.keys() <= by_number.keys():
        selected = [by_number[number] for number in numbers]
    else:
        return "Enter group numbers from the list."
    return preview_cleanup(None, title, inventory, selected, with_images="+images" in tokens)


def confirm(screen, title, lines):
    if screen is None:
        print("\n".join(lines))
        return input("Press Enter to remove the listed items, or q then Enter to go back: ") == ""
    start = 0
    previous_width = None
    while True:
        height, width = screen.getmaxyx()
        if width != previous_width:
            rows = [row for line in lines for row in textwrap.wrap(line, max(1, width - 1))]
            previous_width = width
        page = max(1, height - HEADER_ROWS - 1)
        last = max(0, len(rows) - page)
        start = min(start, last)
        footer = [
            f"{start + 1}–{min(start + page, len(rows))} of {len(rows)}   Up/Down: scroll   Enter: remove   Esc: back"]
        draw_menu(screen, title, rows, start, footer)
        key = screen.getch()
        if key == ESCAPE_KEY:
            return False
        if key in ENTER_KEYS:
            return True
        if key == curses.KEY_UP:
            start = max(0, start - 1)
        elif key == curses.KEY_DOWN:
            start = min(last, start + 1)


def preview_cleanup(screen, title, inventory, groups=(), *, with_images=False, whole_host=False):
    lines = []
    selected = inventory if whole_host else list(dict.fromkeys(
        container for _, members in groups for container in members))
    selected = keep_shared_relays(selected, inventory, lines)
    images = find_images_to_remove(selected, inventory, whole_host, lines) if with_images or whole_host else {}
    if not selected and not images:
        return " ".join(lines) or "Nothing to remove."
    if whole_host:
        lines.append("Entire Docker host, including unrelated projects")
    lines.append("Containers to stop and remove:")
    lines.extend(f"  {container.name} [{container.state}]" for container in selected)
    if images:
        lines.append("Images to remove:")
        lines.extend("  " + ", ".join(tags) for tags in images.values())
    if not confirm(screen, title, lines):
        return ""
    messages = ["Cleanup complete."]
    try:
        remove_containers(selected, messages)
        if images:
            remove_images(images, messages)
    except KeyboardInterrupt:
        print("Cleanup interrupted. Check the remaining containers and images.", file=sys.stderr)
        raise SystemExit(130) from None
    return " ".join(messages)


def menu(screen, title, list_only=False):
    status = ""
    while status is not None:
        inventory = list_containers()
        groups, workspace_count = group_containers(inventory)
        if screen is not None:
            status = interactive_menu(screen, title, groups, workspace_count, inventory, status or
                                      ("" if groups else "No OPK containers found."))
        else:
            print(title)
            print("-" * len(title))
            print_groups(groups, workspace_count)
            if not groups:
                print("No OPK containers found.")
            if status:
                print(status)
            if list_only:
                return
            status = text_menu(title, groups, workspace_count, inventory)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true",
                        help="list OPK workspaces, unmatched TURN relays and possible OPK containers, then exit")
    args = parser.parse_args()
    host = os.environ.get("DOCKER_HOST")
    if host and not os.environ.get("DOCKER_CONTEXT"):
        target = f"Docker host: {printable(host)}"
    else:
        context = os.environ.get("DOCKER_CONTEXT") or docker("context", "show").strip()
        os.environ["DOCKER_CONTEXT"] = context
        target = f"Docker context: {printable(context)}"
    title = f"Open Perception Kit containers ({target})"
    full_menu_is_requested = not args.list
    interactive_terminal_supported = sys.stdin.isatty() and sys.stdout.isatty() and os.environ.get("TERM", "dumb") != "dumb"
    if full_menu_is_requested and interactive_terminal_supported:
        try:
            curses.wrapper(menu, title)
            return
        except curses.error:
            pass
    menu(None, title, args.list)


if __name__ == "__main__":
    try:
        main()
    except (EOFError, KeyboardInterrupt):
        print()
    except FileNotFoundError as error:
        sys.exit(f"Docker command failed: {error}")
    except subprocess.CalledProcessError as error:
        sys.exit(error.stderr.strip() or str(error))
