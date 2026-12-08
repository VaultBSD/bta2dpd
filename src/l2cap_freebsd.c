/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "l2cap_freebsd.h"

#ifdef __FreeBSD__

#include <errno.h>
#include <fcntl.h>
#include <netgraph/bluetooth/include/ng_bluetooth.h>
#include <poll.h>
#include <string.h>
#include <sys/endian.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int hci_cmd_sync(int hfd, uint16_t opcode, void *param, size_t plen, void *rp, size_t rlen) {
  struct bt_devreq req;

  memset(&req, 0, sizeof(req));
  req.opcode = opcode;
  req.cparam = param;
  req.clen = plen;
  req.rparam = rp;
  req.rlen = rlen;

  if (bt_devreq(hfd, &req, 3) < 0)
    return -1;
  if (rlen > 0 && ((uint8_t *)rp)[0] != 0)
    return -1;
  return 0;
}

static void ensure_ssp_enabled(int hfd) {
  uint8_t rp[2];
  uint8_t orig_scan = 0x02;
  uint8_t ssp = 0;
  uint8_t sc = 0;
  uint8_t zero = 0;
  uint8_t one = 1;

  memset(rp, 0, sizeof(rp));
  if (hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, 0x0055), NULL, 0, rp, sizeof(rp))
      == 0)
    ssp = rp[1];

  memset(rp, 0, sizeof(rp));
  if (hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, 0x0079), NULL, 0, rp, sizeof(rp))
      == 0)
    sc = rp[1];

  if (ssp == 1 && sc == 1)
    return;

  memset(rp, 0, sizeof(rp));
  if (hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, NG_HCI_OCF_READ_SCAN_ENABLE), NULL, 0,
                   rp, sizeof(rp))
      == 0)
    orig_scan = rp[1];

  if (orig_scan != 0)
    (void)hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, NG_HCI_OCF_WRITE_SCAN_ENABLE),
                       &zero, 1, rp, 1);
  if (ssp != 1)
    (void)hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, NG_HCI_OCF_WRITE_SIMPLE_PAIRING),
                       &one, 1, rp, 1);
  if (sc != 1)
    (void)hci_cmd_sync(
        hfd,
        NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, NG_HCI_OCF_WRITE_SECURE_CONNECTIONS_HOST_SUPPORT),
        &one, 1, rp, 1);
  if (orig_scan != 0)
    (void)hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, NG_HCI_OCF_WRITE_SCAN_ENABLE),
                       &orig_scan, 1, rp, 1);
}

static int wait_hci_event(struct bta2dpd_state *st, int hfd, uint8_t want_evt, uint16_t want_opcode,
                          uint16_t handle, uint8_t *out_status, uint8_t *out_enc) {
  struct timespec start;
  struct timespec now;

  clock_gettime(CLOCK_MONOTONIC, &start);
  while (atomic_load(&st->running) != 0) {
    uint8_t buf[258];
    ng_hci_event_pkt_t *hdr;
    ssize_t n;

    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - start.tv_sec >= 5)
      return -1;

    n = bt_devrecv(hfd, buf, sizeof(buf), 1);
    if (n < 0) {
      if (errno == ETIMEDOUT || errno == EINTR)
        continue;
      return -1;
    }
    if ((size_t)n < sizeof(*hdr))
      continue;
    hdr = (ng_hci_event_pkt_t *)buf;
    if (hdr->type != NG_HCI_EVENT_PKT)
      continue;
    if ((size_t)n < sizeof(*hdr) + (size_t)hdr->length)
      continue;

    if (hdr->event == NG_HCI_EVENT_COMMAND_STATUS) {
      ng_hci_command_status_ep *ep;

      if ((size_t)hdr->length < sizeof(*ep))
        continue;
      ep = (ng_hci_command_status_ep *)(hdr + 1);
      if (le16toh(ep->opcode) == want_opcode && ep->status != 0) {
        *out_status = ep->status;
        return -1;
      }
    } else if (hdr->event == NG_HCI_EVENT_DISCON_COMPL) {
      ng_hci_discon_compl_ep *ep;

      if ((size_t)hdr->length < sizeof(*ep))
        continue;
      ep = (ng_hci_discon_compl_ep *)(hdr + 1);
      if (le16toh(ep->con_handle) == handle)
        return -1;
    } else if (hdr->event == want_evt && want_evt == NG_HCI_EVENT_AUTH_COMPL) {
      ng_hci_auth_compl_ep *ep;

      if ((size_t)hdr->length < sizeof(*ep))
        continue;
      ep = (ng_hci_auth_compl_ep *)(hdr + 1);
      if (le16toh(ep->con_handle) == handle) {
        *out_status = ep->status;
        return 0;
      }
    } else if (hdr->event == want_evt && want_evt == NG_HCI_EVENT_ENCRYPTION_CHANGE) {
      ng_hci_encryption_change_ep *ep;

      if ((size_t)hdr->length < sizeof(*ep))
        continue;
      ep = (ng_hci_encryption_change_ep *)(hdr + 1);
      if (le16toh(ep->con_handle) == handle) {
        *out_status = ep->status;
        if (out_enc != NULL)
          *out_enc = ep->encryption_enable;
        return 0;
      }
    }
  }
  return -1;
}

static int find_open_acl_con(int hfd, const bdaddr_t *remote, ng_hci_node_con_ep *out) {
  struct ng_btsocket_hci_raw_con_list cl;
  ng_hci_node_con_ep cons[16];

  memset(&cl, 0, sizeof(cl));
  cl.num_connections = 16;
  cl.connections = cons;
  if (ioctl(hfd, SIOC_HCI_RAW_NODE_GET_CON_LIST, &cl) < 0)
    return 0;

  for (uint32_t j = 0; j < cl.num_connections; j++) {
    if (cons[j].link_type == NG_HCI_LINK_ACL && cons[j].state == NG_HCI_CON_OPEN
        && memcmp(&cons[j].bdaddr, remote, sizeof(cons[j].bdaddr)) == 0) {
      *out = cons[j];
      return 1;
    }
  }
  return 0;
}

int bta2dpd_ensure_acl_encrypted(struct bta2dpd_state *st, int *hold_fd_out) {
  struct bt_devfilter flt;
  struct sockaddr_l2cap l2sa;
  ng_hci_node_con_ep found;
  int hfd;
  int hold_fd = -1;
  int have_con = 0;

  if (hold_fd_out != NULL)
    *hold_fd_out = -1;

  hfd = bt_devopen(st->cfg.hci_node);
  if (hfd < 0)
    return -1;

  ensure_ssp_enabled(hfd);

  memset(&found, 0, sizeof(found));
  have_con = find_open_acl_con(hfd, &st->cfg.remote_bdaddr, &found);
  if (have_con && found.encryption_mode != NG_HCI_ENCRYPTION_MODE_NONE) {
    bt_devclose(hfd);
    return 0;
  }

  hold_fd = socket(PF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK, BLUETOOTH_PROTO_L2CAP);
  if (hold_fd < 0) {
    bt_devclose(hfd);
    return -1;
  }

  memset(&l2sa, 0, sizeof(l2sa));
  l2sa.l2cap_len = sizeof(l2sa);
  l2sa.l2cap_family = AF_BLUETOOTH;
  memcpy(&l2sa.l2cap_bdaddr, &st->local_bdaddr, sizeof(l2sa.l2cap_bdaddr));
  if (bind(hold_fd, (struct sockaddr *)&l2sa, sizeof(l2sa)) < 0) {
    close(hold_fd);
    bt_devclose(hfd);
    return -1;
  }

  memset(&l2sa, 0, sizeof(l2sa));
  l2sa.l2cap_len = sizeof(l2sa);
  l2sa.l2cap_family = AF_BLUETOOTH;
  memcpy(&l2sa.l2cap_bdaddr, &st->cfg.remote_bdaddr, sizeof(l2sa.l2cap_bdaddr));
  l2sa.l2cap_psm = htole16(NG_L2CAP_PSM_SDP);
  if (connect(hold_fd, (struct sockaddr *)&l2sa, sizeof(l2sa)) < 0 && errno != EINPROGRESS) {
    close(hold_fd);
    bt_devclose(hfd);
    return -1;
  }

  if (!have_con) {
    struct bt_devfilter con_flt;
    struct bt_devfilter old_flt;
    bool have_old_flt = false;
    struct timespec start;
    struct timespec now;

    memset(&con_flt, 0, sizeof(con_flt));
    bt_devfilter_pkt_set(&con_flt, NG_HCI_EVENT_PKT);
    bt_devfilter_evt_set(&con_flt, NG_HCI_EVENT_CON_COMPL);
    bt_devfilter_evt_set(&con_flt, NG_HCI_EVENT_DISCON_COMPL);
    if (bt_devfilter(hfd, &con_flt, &old_flt) == 0)
      have_old_flt = true;

    clock_gettime(CLOCK_MONOTONIC, &start);
    while (atomic_load(&st->running) != 0) {
      struct pollfd pfds[2];
      long elapsed_us;
      long rem_us;
      int wait_ms;
      int pr;

      have_con = find_open_acl_con(hfd, &st->cfg.remote_bdaddr, &found);
      if (have_con)
        break;

      clock_gettime(CLOCK_MONOTONIC, &now);
      elapsed_us = bta2dpd_timespec_diff_us(&now, &start);
      rem_us = 6000000L - elapsed_us;
      if (rem_us <= 0L)
        break;
      wait_ms = (int)((rem_us + 999L) / 1000L);
      if (wait_ms > 500)
        wait_ms = 500;

      pfds[0].fd = hold_fd;
      pfds[0].events = POLLOUT;
      pfds[0].revents = 0;
      pfds[1].fd = hfd;
      pfds[1].events = POLLIN;
      pfds[1].revents = 0;

      pr = poll(pfds, 2, wait_ms);
      if (pr < 0) {
        if (errno == EINTR)
          continue;
        break;
      }
      if ((pfds[1].revents & POLLIN) != 0) {
        uint8_t evt_buf[258];
        (void)bt_devrecv(hfd, evt_buf, sizeof(evt_buf), 0);
      }
      if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        have_con = find_open_acl_con(hfd, &st->cfg.remote_bdaddr, &found);
        break;
      }
    }

    if (have_old_flt)
      (void)bt_devfilter(hfd, &old_flt, NULL);
  }

  if (!have_con) {
    bta2dpd_log(1, "ACL connection not open for security setup\n");
    close(hold_fd);
    bt_devclose(hfd);
    return -1;
  }

  if (found.encryption_mode == NG_HCI_ENCRYPTION_MODE_NONE) {
    ng_hci_auth_req_cp acp;
    ng_hci_set_con_encryption_cp ecp;
    uint8_t status = 0;
    uint8_t enc = 0;

    memset(&flt, 0, sizeof(flt));
    bt_devfilter_pkt_set(&flt, NG_HCI_EVENT_PKT);
    bt_devfilter_evt_set(&flt, NG_HCI_EVENT_COMMAND_STATUS);
    bt_devfilter_evt_set(&flt, NG_HCI_EVENT_AUTH_COMPL);
    bt_devfilter_evt_set(&flt, NG_HCI_EVENT_ENCRYPTION_CHANGE);
    bt_devfilter_evt_set(&flt, NG_HCI_EVENT_DISCON_COMPL);
    if (bt_devfilter(hfd, &flt, NULL) < 0) {
      close(hold_fd);
      bt_devclose(hfd);
      return -1;
    }

    acp.con_handle = htole16(found.con_handle);
    if (bt_devsend(hfd, NG_HCI_OPCODE(NG_HCI_OGF_LINK_CONTROL, NG_HCI_OCF_AUTH_REQ), &acp,
                   sizeof(acp))
            < 0
        || wait_hci_event(st, hfd, NG_HCI_EVENT_AUTH_COMPL,
                          NG_HCI_OPCODE(NG_HCI_OGF_LINK_CONTROL, NG_HCI_OCF_AUTH_REQ),
                          found.con_handle, &status, NULL)
               < 0
        || status != 0) {
      bta2dpd_log(0, "ACL Authentication_Requested failed: status=%#x\n", status);
      close(hold_fd);
      bt_devclose(hfd);
      return -1;
    }

    ecp.con_handle = htole16(found.con_handle);
    ecp.encryption_enable = 1;
    if (bt_devsend(hfd, NG_HCI_OPCODE(NG_HCI_OGF_LINK_CONTROL, NG_HCI_OCF_SET_CON_ENCRYPTION), &ecp,
                   sizeof(ecp))
            < 0
        || wait_hci_event(st, hfd, NG_HCI_EVENT_ENCRYPTION_CHANGE,
                          NG_HCI_OPCODE(NG_HCI_OGF_LINK_CONTROL, NG_HCI_OCF_SET_CON_ENCRYPTION),
                          found.con_handle, &status, &enc)
               < 0
        || status != 0 || enc == 0) {
      bta2dpd_log(0, "ACL Set_Connection_Encryption failed: status=%#x enc=%u\n", status, enc);
      close(hold_fd);
      bt_devclose(hfd);
      return -1;
    }
    bta2dpd_log(0, "ACL authenticated and encrypted (handle=%#x)\n", found.con_handle);
  }

  bt_devclose(hfd);
  if (hold_fd_out != NULL)
    *hold_fd_out = hold_fd;
  else
    close(hold_fd);
  return 0;
}

int bta2dpd_connect_l2cap_timeout(struct bta2dpd_state *st, const bdaddr_t *local,
                                  const bdaddr_t *remote, uint16_t psm, uint16_t imtu_req,
                                  int timeout_ms, uint16_t *omtu_out) {
  struct sockaddr_l2cap sa;
  struct timespec start;
  struct timespec now;
  long timeout_us = (timeout_ms > 0) ? ((long)timeout_ms * 1000L) : 30000000L;
  uint16_t mtu;
  socklen_t optlen;
  int flags;
  int fd;
  int rc;

  fd = socket(PF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK, BLUETOOTH_PROTO_L2CAP);
  if (fd < 0)
    return -1;

  if (imtu_req > 0) {
    mtu = imtu_req;
    (void)setsockopt(fd, SOL_L2CAP, SO_L2CAP_IMTU, &mtu, sizeof(mtu));
  }

  memset(&sa, 0, sizeof(sa));
  sa.l2cap_len = sizeof(sa);
  sa.l2cap_family = AF_BLUETOOTH;
  memcpy(&sa.l2cap_bdaddr, local, sizeof(sa.l2cap_bdaddr));
  if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
    close(fd);
    return -1;
  }

  memset(&sa, 0, sizeof(sa));
  sa.l2cap_len = sizeof(sa);
  sa.l2cap_family = AF_BLUETOOTH;
  memcpy(&sa.l2cap_bdaddr, remote, sizeof(sa.l2cap_bdaddr));
  sa.l2cap_psm = htole16(psm);
  rc = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
  if (rc < 0) {
    bool connected = false;

    if (errno != EINPROGRESS && errno != EINTR) {
      close(fd);
      return -1;
    }

    clock_gettime(CLOCK_MONOTONIC, &start);
    while (st == NULL || atomic_load(&st->running) != 0) {
      struct pollfd pfd;
      int so_err = 0;
      int r;

      clock_gettime(CLOCK_MONOTONIC, &now);
      if (bta2dpd_timespec_diff_us(&now, &start) >= timeout_us) {
        errno = ETIMEDOUT;
        close(fd);
        return -1;
      }

      pfd.fd = fd;
      pfd.events = POLLOUT;
      pfd.revents = 0;
      r = poll(&pfd, 1, 100);
      if (r < 0) {
        if (errno == EINTR)
          continue;
        close(fd);
        return -1;
      }
      if (r == 0)
        continue;

      optlen = sizeof(so_err);
      if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &optlen) < 0) {
        close(fd);
        return -1;
      }
      if (so_err != 0) {
        errno = so_err;
        close(fd);
        return -1;
      }
      if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 && (pfd.revents & POLLOUT) == 0) {
        errno = ECONNRESET;
        close(fd);
        return -1;
      }
      connected = true;
      break;
    }
    if (!connected) {
      errno = EINTR;
      close(fd);
      return -1;
    }
  }

  flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0) {
    close(fd);
    return -1;
  }

  mtu = 0;
  optlen = sizeof(mtu);
  if (getsockopt(fd, SOL_L2CAP, SO_L2CAP_OMTU, &mtu, &optlen) != 0 || mtu == 0U)
    mtu = NG_L2CAP_MTU_DEFAULT;

  {
    int sndbuf = (mtu > 4096U) ? (int)mtu * 4 : 16384;
    int actual_sndbuf = 0;

    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
    optlen = sizeof(actual_sndbuf);
    if (getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &actual_sndbuf, &optlen) == 0 && actual_sndbuf > 0) {
      if ((uint32_t)actual_sndbuf < (uint32_t)mtu)
        mtu = (uint16_t)actual_sndbuf;
    }
  }
  if (mtu < 48U)
    mtu = 48U;

  if (omtu_out != NULL)
    *omtu_out = mtu;
  return fd;
}

int bta2dpd_connect_l2cap(struct bta2dpd_state *st, const bdaddr_t *local, const bdaddr_t *remote,
                          uint16_t psm, uint16_t imtu_req, uint16_t *omtu_out) {
  return bta2dpd_connect_l2cap_timeout(st, local, remote, psm, imtu_req, 30000, omtu_out);
}

#endif /* __FreeBSD__ */
