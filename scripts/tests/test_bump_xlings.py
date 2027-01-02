"""Run with python3 -m unittest discover -s scripts/tests."""
import importlib.util
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location('bump_xlings', Path(__file__).parents[1] / 'bump_xlings.py')
xlings = importlib.util.module_from_spec(spec)
spec.loader.exec_module(xlings)

RECIPE = 'package = {\n    xpm = {' + ''.join(
    f'''\n        {platform} = {{
            ["latest"] = {{ ref = "0.9.5" }},
            ["0.9.5"] = {{ old = true }},
        }},''' for platform, _, _ in xlings.PLATFORMS) + '\n    },'
TEST = '''class TestStatic:
    @pytest.mark.static
    def test_v095_urls_and_latest(self, meta):
        assert "previous" in meta.raw_content
        assert meta.raw_content.count('["latest"] = { ref = "0.9.5" }') == 3

    def test_gale(self):
        assert_command_output("gale --version", contains="0.9.5")
'''
HASHES = {suffix: str(i) * 64 for i, (_, _, suffix) in enumerate(xlings.PLATFORMS)}


class Xlings(unittest.TestCase):
    def test_multiple_updates_are_append_only(self):
        recipe, test = RECIPE, TEST
        for version in ['0.9.6', '0.9.10', '0.10.0']:
            recipe, test = xlings.bump(recipe, test, version, HASHES)
            compile(test, 'test_gale.py', 'exec')
            self.assertEqual(recipe.count(f'ref = "{version}"'), 3)
            self.assertEqual(recipe.count('["0.9.5"] = { old = true }'), 3)
            self.assertEqual(test.count('def test_latest('), 1)
            self.assertIn(f'contains="{version}"', test)
            for _, arch, suffix in xlings.PLATFORMS:
                url = f'{xlings.RELEASES}/download/v{version}/gale-v{version}-{suffix}'
                self.assertIn(f'{arch} = {{\n                    url = "{url}",\n                    sha256 = "{HASHES[suffix]}"', recipe)
                self.assertIn(url, test)
            self.assertEqual(xlings.bump(recipe, test, version, HASHES), (recipe, test))
        self.assertEqual(xlings.bump(recipe, test, '0.9.7', HASHES), (recipe, test))

    def test_refuse_unexpected_layouts(self):
        for recipe, test in [(RECIPE.replace('0.9.5', '0.9.3', 1), TEST),
                             (RECIPE + '["0.9.6"] = {}', TEST), (RECIPE, 'changed')]:
            with self.assertRaises(ValueError):
                xlings.bump(recipe, test, '0.9.6', HASHES)
