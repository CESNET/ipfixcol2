/**
 * \file src/plugins/output/forwarder/src/Sender.cpp
 * \author Michal Sedlak <xsedla0v@stud.fit.vutbr.cz>
 * \brief Sender class implementation
 * \date 2021
 */

/* Copyright (C) 2021 CESNET, z.s.p.o.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in
 *    the documentation and/or other materials provided with the
 *    distribution.
 * 3. Neither the name of the Company nor the names of its contributors
 *    may be used to endorse or promote products derived from this
 *    software without specific prior written permission.
 *
 * ALTERNATIVELY, provided that this notice is retained in full, this
 * product may be distributed under the terms of the GNU General Public
 * License (GPL) version 2 or later, in which case the provisions
 * of the GPL apply INSTEAD OF those given above.
 *
 * This software is provided ``as is'', and any express or implied
 * warranties, including, but not limited to, the implied warranties of
 * merchantability and fitness for a particular purpose are disclaimed.
 * In no event shall the company or contributors be liable for any
 * direct, indirect, incidental, special, exemplary, or consequential
 * damages (including, but not limited to, procurement of substitute
 * goods or services; loss of use, data, or profits; or business
 * interruption) however caused and on any theory of liability, whether
 * in contract, strict liability, or tort (including negligence or
 * otherwise) arising in any way out of the use of this software, even
 * if advised of the possibility of such damage.
 *
 */

#include "Sender.h"
#include <libfds.h>
#include <algorithm>

static constexpr const size_t TMPLT_WDRL_ALL_SIZE = 16;

class DrecsForwardIterator {
public:
    DrecsForwardIterator(ipx_msg_ipfix_t *msg) : m_msg(msg) {}

    ipx_ipfix_record *
    get_drec_after_set(fds_ipfix_set_hdr *set_hdr)
    {
        uint32_t drec_cnt = ipx_msg_ipfix_get_drec_cnt(m_msg);
        uint8_t *set_end = (uint8_t *) set_hdr + ntohs(set_hdr->length);

        for (; m_idx < drec_cnt; m_idx++) {
            ipx_ipfix_record *drec = ipx_msg_ipfix_get_drec(m_msg, m_idx);
            if (drec->rec.data > set_end) {
                return drec;
            }
        }

        return nullptr;
    }

    ipx_ipfix_record *
    get_drec_in_set(fds_ipfix_set_hdr *set_hdr)
    {
        uint32_t drec_cnt = ipx_msg_ipfix_get_drec_cnt(m_msg);
        uint8_t *set_start = (uint8_t *) set_hdr;
        uint8_t *set_end = (uint8_t *) set_hdr + ntohs(set_hdr->length);

        for (; m_idx < drec_cnt; m_idx++) {
            ipx_ipfix_record *drec = ipx_msg_ipfix_get_drec(m_msg, m_idx);
            if (drec->rec.data >= set_end) {
                return nullptr;
            }
            if (drec->rec.data >= set_start) {
                return drec;
            }
        }

        return nullptr;
    }

    uint32_t idx() const { return m_idx; }

private:
    ipx_msg_ipfix_t *m_msg;
    uint32_t m_idx = 0;
};

Sender::Sender(ipx_ctx_t *log_ctx, std::function<void(Message &)> emit_callback, bool do_withdrawals,
               unsigned int tmplts_resend_pkts, unsigned int tmplts_resend_secs,
               size_t max_msg_length) :
    m_log_ctx(log_ctx),
    m_emit_callback(emit_callback),
    m_do_withdrawals(do_withdrawals),
    m_tmplts_resend_pkts(tmplts_resend_pkts),
    m_tmplts_resend_secs(tmplts_resend_secs),
    m_max_msg_length(max_msg_length)
{
}

void
Sender::process_message(ipx_msg_ipfix_t *msg)
{
    // Get current real time
    timespec realtime_ts;
    if (clock_gettime(CLOCK_REALTIME_COARSE, &realtime_ts) != 0) {
        throw errno_runtime_error(errno, "clock_gettime");
    }

    // Begin the message, use the original message header with the sequence number and time replaced
    fds_ipfix_msg_hdr msg_hdr = *(fds_ipfix_msg_hdr *) ipx_msg_ipfix_get_packet(msg);
    msg_hdr.seq_num = htonl(m_seq_num);
    msg_hdr.export_time = htonl(realtime_ts.tv_sec);

    m_message.start(&msg_hdr);

    // Get current time
    time_t now = get_monotonic_time();

    // Send templates update if necessary and possible
    ipx_ipfix_record *drec = ipx_msg_ipfix_get_drec(msg, 0);

    if (drec) {

        const fds_tsnapshot_t *tsnap = drec->rec.snap;

        // If templates changed or any of the resend intervals elapsed
        if (m_tsnap != tsnap
                || (m_tmplts_resend_pkts != 0 && m_pkts_since_tmplts_sent >= m_tmplts_resend_pkts)
                || (m_tmplts_resend_secs != 0 && now - m_last_tmplts_sent_time >= m_tmplts_resend_secs)) {

            process_templates(tsnap, m_seq_num);
        }
    }

    // Get sets from the message
    ipx_ipfix_set *sets;
    size_t num_sets;
    ipx_msg_ipfix_get_sets(msg, &sets, &num_sets);

    // For walking through the parsed ipfix records of the message to get a parsed ipfix record
    // belonging to a set to retieve e.g. a template snapshot from it
    DrecsForwardIterator drecs_iter(msg);

    for (size_t i = 0; i < num_sets; i++) {

        fds_ipfix_set_hdr *set_hdr = sets[i].ptr;
        uint16_t set_id = ntohs(set_hdr->flowset_id);

        // If it's not a template set, add the set as is
        if (set_id != FDS_IPFIX_SET_TMPLT && set_id != FDS_IPFIX_SET_OPTS_TMPLT) {

            ipx_ipfix_record *drec = drecs_iter.get_drec_in_set(set_hdr);

            if (!drec) {
                // No parsed data record belonging to the set means we don't have a template
                // Skip the data set
                continue;
            }

            if (!record_fits_empty_message(drec->rec.tmplt->raw.length)) {
                // All records in this set depend on the template we skipped.
                drecs_iter.get_drec_after_set(set_hdr);
                emit_and_start_new_message(m_seq_num + drecs_iter.idx());
                continue;
            }

            add_data_set(msg, set_hdr, drecs_iter.idx());
            continue;
        }

        // It is a template set...

        // Find first data record after the template set
        ipx_ipfix_record *drec = drecs_iter.get_drec_after_set(set_hdr);

        // The template set is at the end, we'll have to wait for next message to grab the template snapshot
        if (!drec) {
            break;
        }

        // Get template snapshot from the data record after template set
        const fds_tsnapshot_t *tsnap = drec->rec.snap;

        // In case the template set is at the start of the message and we already sent the templates
        if (m_tsnap == tsnap) {
            continue;
        }

        // The next sequence number in case we'll need to start another message
        uint32_t next_seq_num = m_seq_num + drecs_iter.idx();

        process_templates(tsnap, next_seq_num);
    }


    if (!m_message.empty()) {
        m_message.finalize();
        emit_message();
    }

    m_seq_num += ipx_msg_ipfix_get_drec_cnt(msg);
    m_pkts_since_tmplts_sent++;
}


void
Sender::lose_message(ipx_msg_ipfix_t *msg)
{
    m_seq_num += ipx_msg_ipfix_get_drec_cnt(msg);
}

bool
Sender::record_fits_empty_message(size_t record_length) const
{
    return sizeof(fds_ipfix_msg_hdr) + sizeof(fds_ipfix_set_hdr) + record_length <= m_max_msg_length;
}

bool
Sender::fits_in_message(size_t length) const
{
    // Reserve 2 parts, adding a set or a record can add a set header part and a data part
    return m_message.length() + length <= m_max_msg_length
        && m_message.parts_count() + 2 <= MSG_MAX_PARTS;
}

void
Sender::emit_and_start_new_message(uint32_t next_seq_num)
{
    if (!m_message.empty()) {
        m_message.finalize();
        emit_message();
    }

    fds_ipfix_msg_hdr msg_hdr = *m_message.header();
    msg_hdr.seq_num = htonl(next_seq_num);
    m_message.start(&msg_hdr);
}

void
Sender::add_data_set(ipx_msg_ipfix_t *msg, fds_ipfix_set_hdr *set_hdr, uint32_t first_drec_idx)
{
    uint16_t set_len = ntohs(set_hdr->length);

    // The whole set fits into the current message
    if (fits_in_message(set_len)) {
        m_message.add_set(set_hdr);
        return;
    }

    // The whole set fits into a new message
    if (sizeof(fds_ipfix_msg_hdr) + set_len <= m_max_msg_length) {
        emit_and_start_new_message(m_seq_num + first_drec_idx);
        m_message.add_set(set_hdr);
        return;
    }

    // The set is too large to fit into any message, split it by the records it contains
    uint16_t set_id = ntohs(set_hdr->flowset_id);
    const uint8_t *set_end = (const uint8_t *) set_hdr + set_len;
    uint32_t drec_cnt = ipx_msg_ipfix_get_drec_cnt(msg);

    for (uint32_t idx = first_drec_idx; idx < drec_cnt; idx++) {
        ipx_ipfix_record *drec = ipx_msg_ipfix_get_drec(msg, idx);
        if (drec->rec.data >= set_end) {
            break;
        }

        if (!record_fits_empty_message(drec->rec.size)) {
            IPX_CTX_WARNING(m_log_ctx, "Dropping %u-byte data record from set %u (message limit %zu bytes)",
                unsigned(drec->rec.size), unsigned(set_id), m_max_msg_length);
            emit_and_start_new_message(m_seq_num + idx + 1);
            continue;
        }

        if (!fits_in_message(sizeof(fds_ipfix_set_hdr) + drec->rec.size)) {
            emit_and_start_new_message(m_seq_num + idx);
        }

        m_message.add_data_record(set_id, drec->rec.data, drec->rec.size);
    }
}

void
Sender::process_templates(const fds_tsnapshot_t *tsnap, uint32_t next_seq_num)
{
    const size_t batch_limit = std::min(TMPLTMSG_MAX_LENGTH, m_max_msg_length);
    if (m_do_withdrawals) {
        if (m_message.length() + TMPLT_WDRL_ALL_SIZE > batch_limit && !m_message.empty()) {
            emit_and_start_new_message(next_seq_num);
        }
        m_message.add_template_withdrawal_all();
    }

    tsnapshot_for_each(tsnap, [&](const fds_template *tmplt) {
        if (!record_fits_empty_message(tmplt->raw.length)) {
            IPX_CTX_WARNING(m_log_ctx, "Skipping %u-byte template %u and its data sets (message limit %zu bytes)",
                unsigned(tmplt->raw.length), unsigned(tmplt->id), m_max_msg_length);
            return;
        }

        // Should we start another message?
        if (m_message.length() + sizeof(fds_ipfix_set_hdr) + tmplt->raw.length > batch_limit && !m_message.empty()) {
            emit_and_start_new_message(next_seq_num);
        }

        m_message.add_template(tmplt);
    });


    if (!m_message.empty()) {
        m_message.finalize();
        emit_message();
    }

    m_tsnap = tsnap;
    m_last_tmplts_sent_time = get_monotonic_time();
    m_pkts_since_tmplts_sent = 0;

    fds_ipfix_msg_hdr msg_hdr = *m_message.header();
    msg_hdr.seq_num = htonl(next_seq_num);
    m_message.start(&msg_hdr);
}

void
Sender::emit_message()
{
    m_emit_callback(m_message);
}

void
Sender::clear_templates()
{
    m_tsnap = nullptr;
}
