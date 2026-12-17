#include "../nvme.h"
#include "./ftl.h"

static void bb_init_ctrl_str(FemuCtrl *n)
{
    static int fsid_vbb = 0;
    const char *vbbssd_mn = "FEMU BlackBox-SSD Controller";
    const char *vbbssd_sn = "vSSD";

    nvme_set_ctrl_name(n, vbbssd_mn, vbbssd_sn, &fsid_vbb);
}

static void bb_init(FemuCtrl *n, Error **errp)
{
    if (!ssd_prepare_config(n)) {
        error_setg(errp, "Invalid SSD geometry, placement policy or metadata budget");
        return;
    }
    struct ssd *ssd = n->ssd = g_new0(struct ssd, 1);
    bb_init_ctrl_str(n);
    ssd->dataplane_started_ptr = &n->dataplane_started;
    ssd->ssdname = (char *)n->devname;
    if (!ssd_init(n)) {
        g_clear_pointer(&n->ssd, g_free);
        error_setg(errp, "Failed to initialize BBSSD placement");
    }
}

static void bb_exit(FemuCtrl *n)
{
    ssd_destroy(n->ssd);
    g_clear_pointer(&n->ssd, g_free);
}

static void bb_flip(FemuCtrl *n, NvmeCmd *cmd)
{
    struct ssd *ssd = n->ssd;
    uint32_t cdw10 = le32_to_cpu(cmd->cdw10);

    femu_log("FEMU admin 0xef cdw10=%u\n", cdw10);
    switch (cdw10) {
    case FEMU_ENABLE_GC_DELAY:
        ssd->sp.enable_gc_delay = true;
        femu_log("%s,FEMU GC Delay Emulation [Enabled]!\n", n->devname);
        break;
    case FEMU_DISABLE_GC_DELAY:
        ssd->sp.enable_gc_delay = false;
        femu_log("%s,FEMU GC Delay Emulation [Disabled]!\n", n->devname);
        break;
    case FEMU_ENABLE_DELAY_EMU:
        ssd->sp.pg_rd_lat = n->bb_params.pg_rd_lat;
        ssd->sp.pg_wr_lat = n->bb_params.pg_wr_lat;
        ssd->sp.blk_er_lat = n->bb_params.blk_er_lat;
        ssd->sp.ch_xfer_lat = n->bb_params.ch_xfer_lat;
        femu_log("%s,FEMU Delay Emulation [Enabled]!\n", n->devname);
        break;
    case FEMU_DISABLE_DELAY_EMU:
        ssd->sp.pg_rd_lat = 0;
        ssd->sp.pg_wr_lat = 0;
        ssd->sp.blk_er_lat = 0;
        ssd->sp.ch_xfer_lat = 0;
        femu_log("%s,FEMU Delay Emulation [Disabled]!\n", n->devname);
        break;
    case FEMU_RESET_ACCT:
        n->nr_tt_ios = 0;
        n->nr_tt_late_ios = 0;
        femu_log("%s,Reset tt_late_ios/tt_ios,%lu/%lu\n", n->devname,
                n->nr_tt_late_ios, n->nr_tt_ios);
        break;
    case FEMU_ENABLE_LOG:
        n->print_log = true;
        femu_log("%s,Log print [Enabled]!\n", n->devname);
        break;
    case FEMU_DISABLE_LOG:
        n->print_log = false;
        femu_log("%s,Log print [Disabled]!\n", n->devname);
        break;
    case FEMU_RESET_SSD_STATE:
        ssd_core_reset_state(ssd);
        femu_log("%s, measurement counters reset\n", n->devname);
        break;
    case FEMU_REPORT_SSD_STATE:
        ssd_core_report_state(n);
        break;
    case FEMU_RESET_ACCUMULATED_SSD_STATE:
        ssd_core_reset_accumulated_state(ssd);
        femu_log("%s, accumulated counters reset\n", n->devname);
        break;
    case FEMU_SSD_RESET:
        if (!ssd_init(n)) {
            femu_err("SSD reset failed\n");
            break;
        }
        femu_log("%s, SSD reinitialized\n", n->devname);
        break;
    case FEMU_PREFILL_END:
        femu_log("%s, prefill complete at user page %" PRIu64 "\n",
                 n->devname, ssd->tracker->current_time_ts);
        break;
    default:
        printf("FEMU:%s,Not implemented flip cmd (%u)\n", n->devname, cdw10);
    }
}

static uint16_t bb_nvme_rw(FemuCtrl *n, NvmeNamespace *ns, NvmeCmd *cmd,
                           NvmeRequest *req)
{
    return nvme_rw(n, ns, cmd, req);
}

static uint16_t bb_io_cmd(FemuCtrl *n, NvmeNamespace *ns, NvmeCmd *cmd,
                          NvmeRequest *req)
{
    switch (cmd->opcode) {
    case NVME_CMD_READ:
    case NVME_CMD_WRITE:
        return bb_nvme_rw(n, ns, cmd, req);
    default:
        return NVME_INVALID_OPCODE | NVME_DNR;
    }
}

static uint16_t bb_admin_cmd(FemuCtrl *n, NvmeCmd *cmd)
{
    switch (cmd->opcode) {
    case NVME_ADM_CMD_FEMU_FLIP:
        bb_flip(n, cmd);
        return NVME_SUCCESS;
    default:
        return NVME_INVALID_OPCODE | NVME_DNR;
    }
}

int nvme_register_bbssd(FemuCtrl *n)
{
    n->ext_ops = (FemuExtCtrlOps) {
        .state            = NULL,
        .init             = bb_init,
        .exit             = bb_exit,
        .rw_check_req     = NULL,
        .admin_cmd        = bb_admin_cmd,
        .io_cmd           = bb_io_cmd,
        .get_log          = NULL,
    };

    return 0;
}
