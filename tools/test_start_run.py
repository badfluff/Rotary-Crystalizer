"""Run with: python -m unittest discover tools"""
import unittest

import start_run


class StartRunTest(unittest.TestCase):
    def test_recipe(self):
        segments = [{'kind': 'step', 'to_C': 55, 'duration_h': 4}]
        run = start_run.run_from_scenario({
            'setpoint': {'kind': 'recipe', 'segments': segments},
            'controller': {'name': 'firmware_pid', 'params': {'Ki': 2e-5}},
            'room': {'kind': 'constant'}})
        self.assertEqual(run, {'segments': segments, 'controller': 'firmware_pid',
                               'settings': {'Ki': 2e-5}})

    def test_constant_and_points(self):
        run = start_run.run_from_scenario({'setpoint': {'kind': 'constant', 'T_C': 45}})
        self.assertEqual(run, {'target': 45, 'settings': {}})
        points = {'t_h': [0, 1], 'T_C': [50, 40]}
        run = start_run.run_from_scenario({'setpoint': {'kind': 'points', **points}})
        self.assertEqual(run['points'], points)

    def test_what_the_esp32_cannot_do(self):
        for scenario in ({}, {'setpoint': {'kind': 'points', 'file': 'x.csv'}},
                         {'setpoint': {'kind': 'constant', 'T_C': 45}, 'controller': {'file': 'x.cpp'}}):
            with self.assertRaises(ValueError):
                start_run.run_from_scenario(scenario)


if __name__ == '__main__':
    unittest.main()
