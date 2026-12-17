"""Provisioning tests without USB, radio traffic or pinctl configuration writes."""
import hashlib
import struct
import unittest
from unittest.mock import patch, MagicMock
import wireless as w


class Provisioning(unittest.TestCase):
    def setUp(self):
        self.token='a'*64
        self.cfg=w.config('IEEE',b'password',self.token)

    def test_layout(self):
        self.assertEqual(len(self.cfg),136)
        self.assertEqual(self.cfg[32],4)
        self.assertEqual(self.cfg[33]&3,2)
        # Published WPA2 test vector.
        self.assertEqual(self.cfg[40:72].hex(),
                         'f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e')
        self.assertEqual(self.cfg[-32:],hashlib.sha256(self.token.encode()).digest())
        self.assertNotIn(b'password',self.cfg)
        self.assertNotEqual(self.cfg[72:104],w.config('IEEE',b'password',self.token)[72:104])

    def test_reject_invalid(self):
        for ssid,pw in [('',b'password'),('x'*33,b'password'),('IEEE',b'short'),('IEEE',b'x'*64)]:
            with self.assertRaises(ValueError):
                w.config(ssid,pw,self.token)

    def test_usb_records(self):
        dev=MagicMock()
        dev.__enter__.return_value=dev
        dev.readline.side_effect=[b'DASH 100',b'WIFI CONFIG',b'IP 192.0.2.1']
        with patch.object(w,'dashboard',return_value=dev):
            self.assertEqual(w.join(self.cfg),'192.0.2.1')
        raw=dev.write.call_args.args[0]
        self.assertEqual(len(raw),276)
        for i in range(68):
            self.assertEqual(raw[4*i:4*i+4],b'W'+bytes([i])+self.cfg[2*i:2*i+2])
        self.assertEqual(w.crc16(b'123456789'),0xbb3d)
        self.assertEqual(raw[-4:],struct.pack('<BBH',87,255,w.crc16(self.cfg)))

    def test_fail_closed_before_transfer(self):
        dev=MagicMock()
        dev.__enter__.return_value=dev
        dev.readline.side_effect=[b'DASH 100',b'CONFIG ERROR']
        with patch.object(w,'dashboard',return_value=dev):
            with self.assertRaises(RuntimeError):
                w.join(self.cfg)
        self.assertEqual(dev.write.call_count,2)


if __name__=='__main__':
    unittest.main()
