import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest
import urllib.error
from unittest import mock


SCRIPT_PATH = Path(__file__).resolve().parents[1] / "cyd-package.py"
SPEC = importlib.util.spec_from_file_location("cyd_package", SCRIPT_PATH)
cyd_package = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(cyd_package)


class VersionSelectionTests(unittest.TestCase):
    def test_selects_source_for_first_release(self):
        self.assertEqual(
            cyd_package.select_upload_version("1.0.0", []),
            "1.0.0",
        )

    def test_increments_latest_patch_when_source_is_not_newer(self):
        self.assertEqual(
            cyd_package.select_upload_version(
                "1.0.0", ["1.0.0", "1.0.5"]
            ),
            "1.0.6",
        )

    def test_increments_when_source_matches_published_version(self):
        self.assertEqual(
            cyd_package.select_upload_version("1.0.0", ["1.0.0"]),
            "1.0.1",
        )

    def test_keeps_source_when_newer_than_all_releases(self):
        self.assertEqual(
            cyd_package.select_upload_version(
                "1.2.0", ["1.0.0", "1.1.0"]
            ),
            "1.2.0",
        )

    def test_rejects_malformed_versions(self):
        with self.assertRaises(cyd_package.PackageError):
            cyd_package.select_upload_version("1.0", ["1.0.0"])
        with self.assertRaises(cyd_package.PackageError):
            cyd_package.select_upload_version("1.0.0", ["1.0.01"])


class SourceVersionUpdateTests(unittest.TestCase):
    def test_updates_only_version_and_preserves_crlf_format(self):
        original = (
            '#define CYD_APP_NAME "Example"\r\n'
            '#define CYD_APP_VERSION   "1.0.0"\r\n'
            '#define CYD_APP_ID "example"\r\n'
        ).encode("utf-8")
        with tempfile.TemporaryDirectory() as temporary_directory:
            source = Path(temporary_directory) / "app.cpp"
            source.write_bytes(original)

            cyd_package.update_source_version(source, "1.0.0", "1.0.1")

            self.assertEqual(
                source.read_bytes(),
                original.replace(b'"1.0.0"', b'"1.0.1"'),
            )

    def test_refuses_ambiguous_version_definitions(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            source = Path(temporary_directory) / "app.cpp"
            source.write_text(
                '#define CYD_APP_VERSION "1.0.0"\n'
                '#define CYD_APP_VERSION "1.0.0"\n',
                encoding="utf-8",
            )
            with self.assertRaises(cyd_package.PackageError):
                cyd_package.update_source_version(source, "1.0.0", "1.0.1")


class ApplicationLookupTests(unittest.TestCase):
    @staticmethod
    def http_error(body):
        return urllib.error.HTTPError(
            "https://kangry.com/cyd-apps/index.php?action=app&id=example",
            404,
            "Not Found",
            None,
            io.BytesIO(body),
        )

    def test_only_application_not_found_404_means_unpublished(self):
        error = self.http_error(b'{"error":"Application not found"}')
        with mock.patch.object(
            cyd_package.urllib.request, "urlopen", side_effect=error
        ):
            self.assertEqual(cyd_package.fetch_published_versions("example"), [])

    def test_unrelated_404_is_an_error(self):
        error = self.http_error(b'{"error":"App route not found"}')
        with mock.patch.object(
            cyd_package.urllib.request, "urlopen", side_effect=error
        ):
            with self.assertRaises(cyd_package.PackageError):
                cyd_package.fetch_published_versions("example")

    def test_extracts_and_validates_release_versions(self):
        self.assertEqual(
            cyd_package.extract_published_versions(
                {
                    "id": "example",
                    "releases": [
                        {"version": "1.0.0"},
                        {"version": "1.0.1"},
                    ],
                },
                "example",
            ),
            ["1.0.0", "1.0.1"],
        )
        with self.assertRaises(cyd_package.PackageError):
            cyd_package.extract_published_versions(
                {"id": "example", "releases": [{"version": "latest"}]},
                "example",
            )

    def test_uses_app_key_instead_of_database_id(self):
        self.assertEqual(
            cyd_package.extract_published_versions(
                {
                    "app": {"id": 2, "app_key": "example"},
                    "releases": [{"version": "1.0.0"}],
                },
                "example",
            ),
            ["1.0.0"],
        )

    def test_rejects_mismatched_app_key(self):
        with self.assertRaises(cyd_package.PackageError):
            cyd_package.extract_published_versions(
                {
                    "app": {"id": 2, "app_key": "other"},
                    "releases": [{"version": "1.0.0"}],
                },
                "example",
            )


class UploadRequestTests(unittest.TestCase):
    def test_posts_signed_manifest_and_named_artifacts_without_bearer_token(self):
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = (
            b'{"ok":true,"message":"Release accepted and stored."}'
        )
        with tempfile.TemporaryDirectory() as temporary_directory:
            firmware = Path(temporary_directory) / "example.bin"
            icon = Path(temporary_directory) / "example.bmp"
            firmware.write_bytes(b"firmware-bytes")
            icon.write_bytes(b"icon-bytes")
            manifest = {
                "id": "example",
                "version": "1.0.0",
                "release_signature": "signed-release",
            }

            with mock.patch.object(
                cyd_package.urllib.request, "urlopen", return_value=response
            ) as urlopen:
                result = cyd_package.upload_package(manifest, firmware, icon)

            self.assertTrue(result["ok"])
            request = urlopen.call_args.args[0]
            self.assertIsNone(request.get_header("Authorization"))
            body = request.data
            self.assertIn(b'name="manifest"', body)
            self.assertIn(b'name="artifact_firmware"', body)
            self.assertIn(b'name="artifact_icon"', body)
            self.assertIn(
                json.dumps(manifest, indent=4).encode("utf-8"),
                body,
            )

    def test_does_not_accept_upload_without_success_confirmation(self):
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = (
            b'{"ok":false,"error":"Rejected"}'
        )
        with tempfile.TemporaryDirectory() as temporary_directory:
            firmware = Path(temporary_directory) / "example.bin"
            icon = Path(temporary_directory) / "example.bmp"
            firmware.write_bytes(b"firmware-bytes")
            icon.write_bytes(b"icon-bytes")
            with mock.patch.object(
                cyd_package.urllib.request, "urlopen", return_value=response
            ):
                with self.assertRaisesRegex(
                    cyd_package.PackageError, "Upload failed: Rejected"
                ):
                    cyd_package.upload_package({"id": "example"}, firmware, icon)

    def test_canonical_release_payload_is_sorted_and_excludes_signature(self):
        manifest = {
            "version": "1.0.0",
            "id": "example",
            "release_signature": "not part of its own signature",
        }
        expected = (
            cyd_package.RELEASE_SIGNATURE_DOMAIN
            + b'{"id":"example","version":"1.0.0"}'
        )
        self.assertEqual(
            cyd_package.release_signature_payload(manifest),
            expected,
        )


if __name__ == "__main__":
    unittest.main()
