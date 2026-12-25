/* SPDX-License-Identifier: GPL-3.0-only */
#include "radio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static json_object *parse(const char *dialect, const char *j)
{
	json_object *in = json_tokener_parse(j), *out = mm_radio_from_at(dialect, in);
	assert(in && out);
	json_object_put(in);
	return out;
}

static const char *field(json_object *obj, const char *k)
{
	return json_object_get_string(json_object_object_get(obj, k));
}

int main(void)
{
	char why[256];
	json_object *r, *raw, *want, *q;
	r = parse("foxconn-sdx", "{\"AT^SLMODE?\":\"^SLMODE: 1,6\",\"AT^BAND_PREF?\":\"NR5G,Enable Bands :1,\\r\\n 3,78\\r\\nNR5G,Disable Bands:79\\r\\nOK\"}");
	raw = json_object_object_get(r, "raw");
	assert(!strcmp(field(raw, "NR5G"), "1,3,78"));
	json_object_put(r);
	r = parse("foxconn-sdx", "{\"AT^SLMODE?\":\"^SLMODE: 1,6\",\"AT^BAND_PREF?\":\"NR5G,Enable Bands :1,3,78 NR5G,Disable Bands:79\\r\\nOK\"}");
	assert(!strcmp(field(json_object_object_get(r, "raw"), "NR5G"), "1,3,78"));
	json_object_put(r);
	r = parse("foxconn-t77", "{\"AT^SLMODE?\":\"^SLMODE: 1,30\",\"AT^SLBAND?\":\"^SLBAND: LTE,Enabled,3,7,20\\r\\nOK\"}");
	assert(!strcmp(field(json_object_object_get(r, "raw"), "LTE"), "3,7,20"));
	json_object_put(r);
	r = parse("foxconn-sdx", "{\"AT^SLMODE?\":\"^SLMODE: 1,6\",\"AT^BAND_PREF?\":\"NR5G,Enable Bands :1,3,bad\\r\\nOK\"}");
	assert(!field(json_object_object_get(r, "raw"), "NR5G"));
	json_object_put(r);
	r = parse("foxconn-sdx", "{\"AT^SLMODE?\":\"^SLMODE: 1,6\",\"AT^BAND_PREF?\":\"NR5G_NSA,Enable Bands :1,78\\r\\nNR5G_SA,Enable Bands :79\\r\\nOK\"}");
	raw = json_object_object_get(r, "raw");
	assert(!strcmp(field(raw, "NR5G_NSA"), "1,78"));
	assert(!strcmp(field(raw, "NR5G_SA"), "79"));
	assert(!strcmp(field(raw, "NR5G"), "1,78,79"));
	/* the NSA and SA rollback apart: tests/test_radio.py (d0accced) */
	json_object_put(r);
	r = parse("fibocom-mtk", "{\"AT+GTACT?\":\"+GTACT: 2,3,3,103\",\"AT+EMMCHLCK?\":\"+EMMCHLCK: 1,7,0,1650,0,3\"}");
	assert(json_object_get_int(json_object_object_get(json_object_object_get(r, "cell_lock"), "pci")) == 0);
	assert(json_object_object_get_ex(json_object_object_get(r, "cell_lock"), "pci", NULL));
	json_object_put(r);
	r = parse("fibocom-mtk", "{\"AT+GTACT?\":\"+GTACT: 2,3,3,103\",\"AT+EMMCHLCK?\":\"+EMMCHLCK: 1,7,0,1650,garbage,3\"}");
	assert(!json_object_object_get(r, "cell_lock_rats"));
	json_object_put(r);
	r = parse("fibocom-mtk", "{\"AT+GTACT?\":\"+GTACT: 20,6,3,0\"}");
	assert(json_object_get_boolean(json_object_object_get(r, "bands_any")));
	json_object_put(r);
	q = json_tokener_parse("{\"lockband\":{\"LTE\":{\"lock_band\":[null,\"3\"]}}}");
	r = mm_radio_from_qmodem(NULL, q);
	assert(r);
	want = json_tokener_parse("{\"bands\":[\"eutran-3\"]}");
	assert(!mm_radio_plan("qmodem", "quectel", r, want, why, sizeof(why)));
	json_object_put(q);
	json_object_put(r);
	json_object_put(want);
	r = parse("quectel", "{\"AT+QNWPREFCFG=\\\"mode_pref\\\"\":\"+QNWPREFCFG: \\\"mode_pref\\\",LTE:NR5G\",\"AT+QNWPREFCFG=\\\"nsa_nr5g_band\\\"\":\"+QNWPREFCFG: \\\"nsa_nr5g_band\\\",\"}");
	want = json_tokener_parse("{\"bands\":[\"ngran-78\"]}");
	assert(!mm_radio_plan("at", "quectel", r, want, why, sizeof(why)));
	json_object_put(want);
	json_object_put(r);
	r = mm_fibocom_temp_from_at("+ETHERMAL: 0,32767\r\n+ETHERMAL: 1,53\r\n+ETHERMAL: 2,57",
				    "+GTSENRDTEMP: 1,45485");
	assert(r && json_object_get_double(json_object_object_get(r, "modem_c")) == 57);
	json_object_put(r);
	r = mm_fibocom_temp_from_at("+ETHERMAL: 0,-127", "+GTSENRDTEMP: 1,45485");
	assert(r && json_object_get_double(json_object_object_get(r, "modem_c")) > 45.48);
	json_object_put(r);
	assert(!mm_fibocom_temp_from_at("+ETHERMAL: 0,  ", "+GTSENRDTEMP: 2,45485"));
	/* a flat 0 is no reading (the owner's bench, 2026-12-22): the other sensor is taken, or none */
	r = mm_fibocom_temp_from_at("+ETHERMAL: 0,0\r\n+ETHERMAL: 1,-127", "+GTSENRDTEMP: 1,45485");
	assert(r && json_object_get_double(json_object_object_get(r, "modem_c")) > 45.48);
	json_object_put(r);
	/* thousandths near zero are not 100 °C (audit of r70) */
	assert(!mm_fibocom_temp_from_at("+ETHERMAL: 3, 0, -127, -28479, 32767, 0, 0, 255", "+GTSENRDTEMP: 1,100"));
	r = mm_fibocom_temp_from_at("+ETHERMAL: 3, 25,", NULL);
	assert(r && json_object_get_double(json_object_object_get(r, "modem_c")) == 25);
	json_object_put(r);
	r = mm_fibocom_temp_from_at("+ETHERMAL: 3, 25, -127, -28479, 32767, 0, 0, 255,", NULL);
	assert(r && json_object_get_double(json_object_object_get(r, "modem_c")) == 25);
	json_object_put(r);
	assert(!mm_fibocom_temp_from_at("+ETHERMAL: 0,0", "+GTSENRDTEMP: 1,0"));
	/* the owner's FM350 as it answered (2026-12-22): eight fields, the temperature second, the SoC sensor a bare 0 */
	r = mm_fibocom_temp_from_at("+ETHERMAL: 3, 25, -127, -28479, 32767, 0, 0, 255\r\n\r\n+ETHERMAL: 3, 25, -127, -28479, 32767, 0, 0, 255",
				    "+GTSENRDTEMP: 1,0");
	assert(r && json_object_get_double(json_object_object_get(r, "modem_c")) == 25);
	json_object_put(r);
	assert(!mm_heat_from_at("TSENS: 0C", NULL));
	assert(!mm_quectel_temp_from_at("+QTEMP: 0,0,0"));
	r = mm_cells_from_at("quectel-ep06", "+QCAINFO: \"PCC\",2850,100,\"LTE BAND 7\",2,123,-93,-12,-72,16\r\n"
			     "+QRSRP: -95,-99,-140,-32768,LTE\r\nOK");
	assert(r);
	raw = json_object_array_get_idx(json_object_object_get(r, "cells"), 0);
	assert(json_object_array_length(json_object_object_get(raw, "chains")) == 2);
	json_object_put(r);
	r = mm_cells_from_at("quectel-ep06", "+QCAINFO: \"PCC\",2850,100,\"LTE BAND 7\",2,123,-93,-12,-72,16\r\n"
			     "+QRSRP: -140,-32768,-90,-91,LTE\r\nOK");
	assert(r);
	raw = json_object_array_get_idx(json_object_object_get(r, "cells"), 0);
	assert(!json_object_object_get(raw, "chains"));
	json_object_put(r);
	puts("PASS: Foxconn lists and rollback, Fibocom PCI 0, incomplete Quectel/QModem snapshots and FM350/EP06 telemetry");
	return 0;
}
